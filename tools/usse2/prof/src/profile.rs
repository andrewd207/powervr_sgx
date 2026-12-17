// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Joseph Telaak
//! The profiling run: compile the shader, then one neutralised variant per
//! line, and attribute the operations by what each neutralisation removes.
//!
//! The order of work is fixed and small. Compile the shader once; then for
//! every candidate line, substitute that line's right-hand side with a fresh
//! uniform, compile it, and compare the decoded operations. Each compile is
//! one process, run one at a time -- the compilers are not parallel-safe and
//! a corpus of a few hundred shaders would otherwise fan out.
//!
//! The output line is not neutralised: it is the shader's defining write, so
//! neutralising it would change the shader rather than remove one line's
//! work. Its pack is attributed to it as leftover instead.
//!
//! The base program is decoded once, and every variant is decoded too, so the
//! attribution can diff operations rather than exact words; the decode is the
//! cheap local part, the compiles are the expensive remote ones.

use std::collections::BTreeMap;
use std::path::Path;

use crate::attrib::{self, Edit, MnemonicMultiset};
use crate::compile::{self, Compiler};
use crate::dis::{Dis, Mnemonics};
use crate::neutral;
use crate::source::{Source, Stage, is_output_line};
use crate::words::{Output, Word};

/// How the run is asked to work.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Plan<'a> {
    /// The compiler to use.
    pub compiler: &'a Compiler,
    /// The disassembler, to decode the base program and each variant.
    pub dis: &'a Dis,
    /// Where the repository's work directory is.
    pub root: &'a Path,
    /// Where the run's own files go.
    pub dir: &'a Path,
}

/// What one line cost, and what it is made of.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct LineCost {
    /// The line's number.
    pub line: usize,
    /// The line's text.
    pub text: String,
    /// How the line was taken out.
    pub edit: Edit,
    /// Whether the neutralised variant compiled.
    pub compiled: bool,
    /// The words the line owns.
    pub own: Vec<Word>,
    /// The compiler's complaint when the variant did not compile.
    pub log: Option<String>,
    /// The shader's stage, for the report's output note.
    pub stage: Stage,
}

/// A whole profiling run: the base program and what each line cost.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Report {
    /// The compiler the run used.
    pub compiler: String,
    /// The shader's name and stage.
    pub name: String,
    pub stage: Stage,
    /// The base program, as the compiler left it.
    pub base: Output,
    /// The base main program's mnemonics, aligned to `base.main.words`.
    pub main_mnemonics: Mnemonics,
    /// The base secondary program's mnemonics, aligned to `base.sec.words`.
    pub sec_mnemonics: Mnemonics,
    /// One entry per candidate line, in source order.
    pub lines: Vec<LineCost>,
    /// The base's words no single line owns: ambiguous operations, or
    /// intrinsic words with no output line to claim them.
    pub shared: Vec<Word>,
}

impl Report {
    /// A map from a base word to its mnemonic, for pricing and listing.
    ///
    /// A word that occurs twice maps to the same mnemonic, since the same
    /// bits decode the same way.
    pub fn word_mnemonics(&self) -> BTreeMap<(u32, u32), Option<String>> {
        let mut map = BTreeMap::new();
        for (word, mnemonic) in self.base.main.words.iter().zip(self.main_mnemonics.iter()) {
            map.entry((word.low, word.high))
                .or_insert_with(|| mnemonic.clone());
        }
        for (word, mnemonic) in self.base.sec.words.iter().zip(self.sec_mnemonics.iter()) {
            map.entry((word.low, word.high))
                .or_insert_with(|| mnemonic.clone());
        }
        map
    }
}

/// Run the whole profile of one shader.
pub fn profile(plan: &Plan, source: &Source, text: &str) -> Result<Report, String> {
    let name = source.name.clone();
    // The base: one compile of the source as it stands.
    let base_out = compile_one(plan, "base", text, &name)?;
    if !attrib::compiled(&base_out) {
        let log = base_out.header.log.clone().unwrap_or_default();
        return Err(format!("the shader did not compile: {log}"));
    }

    // Decode the base once, per program, so the report can price and count.
    let main_mnemonics = plan.dis.decode(&base_out.main.words)?;
    let sec_mnemonics = plan.dis.decode(&base_out.sec.words)?;

    // The base words with their mnemonics aligned, both programs together.
    let mut base_words: Vec<Word> = Vec::new();
    let mut base_mnemonics: Vec<Option<String>> = Vec::new();
    for (w, m) in base_out.main.words.iter().zip(main_mnemonics.iter()) {
        base_words.push(*w);
        base_mnemonics.push(m.clone());
    }
    for (w, m) in base_out.sec.words.iter().zip(sec_mnemonics.iter()) {
        base_words.push(*w);
        base_mnemonics.push(m.clone());
    }
    let base_ms = attrib::mnemonic_multiset(&base_mnemonics);

    // The output line, which is not neutralised and owns the leftover pack.
    let output_line = source
        .lines
        .iter()
        .find(|l| is_output_line(l, source.stage))
        .map(|l| l.number);

    // The declared types, so an assignment to a local can be substituted.
    let line_texts: Vec<String> = source.lines.iter().map(|l| l.text.clone()).collect();
    let types = neutral::NameTypes::from_source(&line_texts);

    // Neutralise each candidate line but the output, compile, decode, and
    // record the operations its neutralisation removed.
    let mut removed: BTreeMap<usize, MnemonicMultiset> = BTreeMap::new();
    let mut status: BTreeMap<usize, (bool, Option<String>)> = BTreeMap::new();
    let mut index = 0;
    for line in source.candidates() {
        // The output line is special. A bare reference on it (`gl_FragColor
        // = r;`) means the line's only work is the pack; neutralising it
        // would make `r` dead and cascade the whole shader, so it is left
        // alone and the pack is attributed to it as leftover. A computation
        // on it (`gl_FragColor = v * 2.0;`) is the line's own work, so it is
        // neutralised like any other line.
        if Some(line.number) == output_line {
            let rhs = line
                .text
                .split_once('=')
                .map(|(_, r)| r.trim().trim_end_matches(';').trim())
                .unwrap_or("");
            if output_rhs_is_bare(rhs) {
                status.insert(line.number, (true, None));
                continue;
            }
        }
        index += 1;
        let original = line.text.clone();
        let neutral = if Some(line.number) == output_line {
            neutral::neutralise_output(&original, index)
        } else {
            neutral::neutralise(&original, index)
                .or_else(|| neutral::neutralise_assignment(&original, index, &types))
        };
        match neutral {
            Some(n) => {
                let vsrc = compile::neutralised_source(source, line.number, &n);
                let out = compile_one(plan, &format!("neu{}", line.number), &vsrc, &name)?;
                if attrib::compiled(&out) {
                    let vwords = attrib::all_words(&out);
                    let vm = plan.dis.decode(&vwords)?;
                    let vms = attrib::mnemonic_multiset(&vm);
                    let rm = attrib::ms_removed(&base_ms, &vms);
                    removed.insert(line.number, rm);
                    status.insert(line.number, (true, None));
                } else {
                    status.insert(line.number, (false, out.header.log.clone()));
                }
            }
            None => {
                // A line this module cannot read: report it, own nothing.
                status.insert(
                    line.number,
                    (false, Some("the line could not be neutralised".to_string())),
                );
            }
        }
    }

    // Attribute the base words to the lines by operation.
    let (attributions, shared) =
        attrib::attribute_lines(&base_words, &base_mnemonics, &removed, output_line);

    // Build a cost entry for every candidate line, so the listing has a row
    // per source line.
    let mut lines = Vec::new();
    for line in source.candidates() {
        let att = attributions.iter().find(|a| a.line == line.number);
        let (compiled, log) = status
            .get(&line.number)
            .cloned()
            .unwrap_or((false, Some("not neutralised".to_string())));
        lines.push(LineCost {
            line: line.number,
            text: line.text.clone(),
            edit: Edit::Neutralise,
            compiled,
            own: att.map(|a| a.own.clone()).unwrap_or_default(),
            log,
            stage: source.stage,
        });
    }

    Ok(Report {
        compiler: plan.compiler.version.to_string(),
        name,
        stage: source.stage,
        base: base_out,
        main_mnemonics,
        sec_mnemonics,
        lines,
        shared,
    })
}

/// One compile, into a directory of its own under the run's directory.
fn compile_one(plan: &Plan, tag: &str, text: &str, name: &str) -> Result<Output, String> {
    let sub = plan.dir.join(tag);
    let src = compile::write_variant(&sub, name, text)?;
    let outdir = sub.join("out");
    let run = compile::compile(plan.compiler, plan.root, &src, &outdir);
    // The compiler's exit code is not trusted: the glibc builds crash after
    // the output is written. The output file is the answer.
    let outpath = compile::output_path(&outdir, name);
    if !outpath.exists() {
        return Err(format!(
            "the compiler produced no output ({}): {}",
            outpath.display(),
            run.stderr.trim()
        ));
    }
    compile::read_output(&outdir, name)
}

/// Whether the output line's right-hand side is a bare reference to a value
/// computed elsewhere, rather than a computation of its own.
///
/// A bare reference -- a single name, with an optional swizzle, and nothing
/// else, as in `gl_FragColor = r;` or `gl_FragColor = r.xy;` -- means the
/// line's only work is the output pack; the value it reads was produced by
/// another line, so neutralising here would make that value dead and cascade.
/// Anything else -- an operator, a function call, a constructor -- is the
/// line's own computation, safe to neutralise.
fn output_rhs_is_bare(rhs: &str) -> bool {
    let t = rhs.trim();
    let mut chars = t.chars();
    match chars.next() {
        Some(c) if c.is_alphabetic() || c == '_' => {}
        _ => return false,
    }
    // The rest may only be name characters or a swizzle dot; an operator,
    // a space or a parenthesis makes it a computation.
    chars.all(|c| c.is_alphanumeric() || c == '_' || c == '.')
}

#[cfg(test)]
mod tests {
    use super::*;

    fn word(low: u32, high: u32) -> Word {
        Word { low, high }
    }

    fn report() -> Report {
        Report {
            compiler: "1.9".to_string(),
            name: "demo".to_string(),
            stage: Stage::Frag,
            base: crate::words::parse(
                "name demo\nstage frag\nok 1\nmain 2\n0000 11111111 22222222\n0001 33333333 44444444\nsec 1\n0000 55555555 66666666\n",
            ),
            main_mnemonics: vec![Some("fma".to_string()), None],
            sec_mnemonics: vec![Some("pck".to_string())],
            lines: vec![],
            shared: vec![],
        }
    }

    #[test]
    fn a_report_maps_each_word_to_its_mnemonic() {
        let r = report();
        let map = r.word_mnemonics();
        assert_eq!(map[&(0x1111_1111, 0x2222_2222)].as_deref(), Some("fma"));
        assert_eq!(map[&(0x5555_5555, 0x6666_6666)].as_deref(), Some("pck"));
        // A word with no mnemonic maps to None.
        assert_eq!(map[&(0x3333_3333, 0x4444_4444)], None);
    }

    #[test]
    fn a_line_keeps_its_words_and_edit() {
        let lc = LineCost {
            line: 4,
            text: "  gl_FragColor = a;".to_string(),
            edit: Edit::Neutralise,
            compiled: true,
            own: vec![word(1, 2)],
            log: None,
            stage: Stage::Frag,
        };
        assert_eq!(lc.own, vec![word(1, 2)]);
        assert!(lc.compiled);
    }

    #[test]
    fn a_bare_reference_is_not_a_computation() {
        assert!(output_rhs_is_bare(" r"));
        assert!(output_rhs_is_bare("r.xy"));
        assert!(output_rhs_is_bare(" r "));
    }

    #[test]
    fn a_computation_is_not_a_bare_reference() {
        assert!(!output_rhs_is_bare("v * 2.0"));
        assert!(!output_rhs_is_bare("vec4(d)"));
        assert!(!output_rhs_is_bare("fract(t) + vec4(d)"));
    }
}