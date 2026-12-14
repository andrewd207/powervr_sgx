//! The profiling run: compile the shader, then one variant per line.
//!
//! The order of work is fixed and small. Compile the shader once; then for
//! every candidate line, build a source with that line taken out or
//! neutralised, compile it, and compare the words. Each compile is one
//! process, run one at a time -- the compilers are not parallel-safe and a
//! corpus of a few hundred shaders would otherwise fan out.
//!
//! A line is tried twice when the first way fails: deleted first, and if the
//! compile then fails, neutralised. A line that compiles neither way is
//! reported with the compiler's own complaint.
//!
//! The base program is decoded once, so the report can price each word by
//! mnemonic and count per program; the decode is the cheap local part, the
//! compiles are the expensive remote ones.

use std::path::Path;

use crate::attrib::{self, Attribution, Edit, Profile, Variant};
use crate::compile::{self, Compiler};
use crate::dis::{Dis, Mnemonics};
use crate::neutral;
use crate::source::{Source, Stage};
use crate::words::{Output, Word};

/// How the run is asked to work.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Plan<'a> {
    /// The compiler to use.
    pub compiler: &'a Compiler,
    /// The disassembler, to decode the base program.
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
    /// Whether the variant compiled.
    pub compiled: bool,
    /// The words the line owns.
    pub own: Vec<Word>,
    /// The words the line shares with another line.
    pub shared: Vec<Word>,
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
    /// The base's words no line explains.
    pub unattributed: Vec<Word>,
}

impl Report {
    /// A map from a base word to its mnemonic, for pricing and listing.
    ///
    /// A word that occurs twice maps to the same mnemonic, since the same
    /// bits decode the same way.
    pub fn word_mnemonics(&self) -> std::collections::BTreeMap<(u32, u32), Option<String>> {
        let mut map = std::collections::BTreeMap::new();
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

    let base_words = attrib::all_words(&base_out);
    let base_set = attrib::multiset(&base_words);

    let mut lines = Vec::new();
    let mut attributions = Vec::new();
    for line in source.candidates() {
        let variant = run_variant(plan, source, line.number, &name)?;
        let att = attrib::attribute(&base_set, &variant);
        lines.push(LineCost {
            line: line.number,
            text: line.text.clone(),
            edit: variant.edit,
            compiled: att.compiled,
            own: att.own.clone(),
            shared: att.shared.clone(),
            log: att.log.clone(),
            stage: source.stage,
        });
        attributions.push(Attribution {
            line: att.line,
            edit: att.edit,
            own: att.own.clone(),
            shared: att.shared.clone(),
            compiled: att.compiled,
            log: att.log.clone(),
        });
    }

    let mut prof = Profile {
        base: base_out.clone(),
        lines: attributions,
    };
    attrib::resolve_shared(&mut prof);
    let unattributed = attrib::unattributed(&prof);

    // Put the resolved ownership back into the report's lines.
    for (i, att) in prof.lines.iter().enumerate() {
        if let Some(lc) = lines.get_mut(i) {
            lc.own = att.own.clone();
            lc.shared = att.shared.clone();
        }
    }

    Ok(Report {
        compiler: plan.compiler.version.to_string(),
        name,
        stage: source.stage,
        base: prof.base.clone(),
        main_mnemonics,
        sec_mnemonics,
        lines,
        unattributed,
    })
}

/// Compile one variant of the source and read what it left.
fn run_variant(plan: &Plan, source: &Source, line: usize, name: &str) -> Result<Variant, String> {
    // The line's own text, for the neutralising rewrite.
    let original = source
        .lines
        .iter()
        .find(|l| l.number == line)
        .map(|l| l.text.clone())
        .unwrap_or_default();

    // First way: the line is gone.
    let deleted = compile::variant_source(source, line, None);
    let out = compile_one(plan, &format!("del{line}"), &deleted, name)?;
    if attrib::compiled(&out) {
        return Ok(Variant {
            line,
            edit: Edit::Delete,
            compiled: true,
            log: None,
            words: attrib::all_words(&out),
        });
    }
    let failed = out.header.log.clone();

    // Second way: the line stays but its work is taken out. `keep` is 0 so
    // no line is dropped; the replacement swaps this line's text.
    if let Some(n) = neutral::neutralise(&original) {
        let neutralised = compile::variant_source(source, 0, Some((line, n.text.clone())));
        let out = compile_one(plan, &format!("neu{line}"), &neutralised, name)?;
        if attrib::compiled(&out) {
            return Ok(Variant {
                line,
                edit: Edit::Neutralise,
                compiled: true,
                log: None,
                words: attrib::all_words(&out),
            });
        }
        // Both ways failed: keep the deletion's complaint, which is the
        // closer one.
        return Ok(Variant {
            line,
            edit: Edit::Delete,
            compiled: false,
            log: failed.or(out.header.log),
            words: vec![],
        });
    }
    Ok(Variant {
        line,
        edit: Edit::Delete,
        compiled: false,
        log: failed,
        words: vec![],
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
            unattributed: vec![],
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
            edit: Edit::Delete,
            compiled: true,
            own: vec![word(1, 2)],
            shared: vec![],
            log: None,
            stage: Stage::Frag,
        };
        assert_eq!(lc.own, vec![word(1, 2)]);
        assert!(lc.compiled);
    }
}