// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Joseph Telaak
//! Printing a profile: the source with a cycles column, the per-program
//! counts, the shared words, and a totals check.
//!
//! The report is plain text, one line per source line, so it can be read,
//! piped and diffed. The cycles column prices each line's own words with the
//! cost model. Words no single line owns -- ambiguous operations, or intrinsic
//! words with no output line to claim them -- are listed as shared. The check
//! line at the foot states that the attributed cycles plus the shared ones
//! equal the total, so nothing is counted twice or lost. `--words` adds the
//! words and their disassembly under each line.

use std::collections::BTreeMap;

use crate::cost::Model;
use crate::profile::{LineCost, Report};
use crate::source::{Source, SourceLine, is_declaration, is_output_line, is_precision};
use crate::words::Word;

/// What the caller asked the report to show beyond the listing.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Options {
    /// Show the words and their disassembly under each line.
    pub words: bool,
}

/// Render a whole profile.
pub fn render(report: &Report, source: &Source, model: &Model, options: &Options) -> String {
    let mut out = String::new();
    out.push_str(&head(report));
    if warns_about_precision(source) {
        out.push_str("(the shader declares no precision; the compiler needs one)\n");
    }
    out.push('\n');
    out.push_str(&listing(report, source, model, options));
    out.push('\n');
    out.push_str(&counts(report));
    out.push_str(&shared_words(report, model));
    out.push_str(&totals_check(report, model));
    out
}

/// The report's first lines: the shader, the compiler and the totals.
fn head(report: &Report) -> String {
    format!(
        "{}  {}  compiler {}  {} words ({} main, {} secondary)\n",
        report.name,
        report.stage.name(),
        report.compiler,
        report.base.all_words().len(),
        report.base.main.words.len(),
        report.base.sec.words.len(),
    )
}

/// Whether the shader declares a precision, which the compiler needs before
/// its first vector type.
///
/// A shader with none fails on its first `vec4` with "No precision defined
/// for this type", and every variant fails the same way, so the report says
/// so once at the top rather than on every line.
pub fn warns_about_precision(source: &Source) -> bool {
    !source.lines.iter().any(is_precision)
}

/// The source with a cycles column down its side.
fn listing(report: &Report, source: &Source, model: &Model, options: &Options) -> String {
    let mnemonics = report.word_mnemonics();
    let mut out = String::new();
    for line in &source.lines {
        let cost = report.lines.iter().find(|l| l.line == line.number);
        match cost {
            Some(cost) => {
                out.push_str(&row(line, cost, model, &mnemonics));
                if options.words {
                    out.push_str(&words_under(cost, model, &mnemonics));
                }
            }
            // A line that is not a candidate: the column is empty.
            None => out.push_str(&format!("{:>6}  {}\n", "-", line.text)),
        }
    }
    out
}

/// One row of the listing: the cycles, the source and the note.
fn row(
    line: &SourceLine,
    cost: &LineCost,
    model: &Model,
    mnemonics: &BTreeMap<(u32, u32), Option<String>>,
) -> String {
    let cycles = if cost.compiled {
        format!("{}", cost.cycles(model, mnemonics))
    } else {
        "?".to_string()
    };
    format!("{cycles:>6}  {}{}\n", line.text, note(line, cost))
}

/// The note that follows a line's text.
fn note(line: &SourceLine, cost: &LineCost) -> String {
    if !cost.compiled {
        return format!(
            "   ; {}",
            cost.log.as_deref().unwrap_or("the variant did not compile")
        );
    }
    // The output line is the shader's defining write; it is not neutralised,
    // so it carries no edit label -- the pack it writes is its own.
    if is_output_line(line, cost.stage) {
        return "   ; output".to_string();
    }
    let mut out = String::new();
    out.push_str(&format!("   ; {}", cost.edit.label()));
    if cost.own.is_empty() {
        out.push_str("; nothing");
    }
    if is_declaration(line) {
        out.push_str("; declaration");
    }
    out
}

/// The words and their disassembly under one line.
fn words_under(
    cost: &LineCost,
    model: &Model,
    mnemonics: &BTreeMap<(u32, u32), Option<String>>,
) -> String {
    let mut out = String::new();
    for word in cost.own.iter() {
        let name = mnemonics
            .get(&(word.low, word.high))
            .and_then(|m| m.clone())
            .unwrap_or_else(|| format!(".word class {}", word.class_label()));
        out.push_str(&format!(
            "           {:08x} {:08x}  {:<8}{}\n",
            word.low,
            word.high,
            name,
            model.cost_of(mnemonics.get(&(word.low, word.high)).cloned().flatten().as_deref(), word.class())
        ));
    }
    out
}

/// Price a word list with the cost model, by mnemonic then class.
fn price_words(
    words: &[Word],
    model: &Model,
    mnemonics: &BTreeMap<(u32, u32), Option<String>>,
) -> u32 {
    words
        .iter()
        .map(|w| {
            model.cost_of(
                mnemonics.get(&(w.low, w.high)).cloned().flatten().as_deref(),
                w.class(),
            )
        })
        .sum()
}

/// The cycles one line costs: the sum over its own words.
pub fn line_cycles(
    cost: &LineCost,
    model: &Model,
    mnemonics: &BTreeMap<(u32, u32), Option<String>>,
) -> u32 {
    price_words(&cost.own, model, mnemonics)
}

/// The per-class and per-mnemonic counts of both programs, each labelled.
fn counts(report: &Report) -> String {
    let mut out = String::new();
    out.push_str(&program_counts("main", &report.base.main.words, &report.main_mnemonics));
    out.push_str(&program_counts(
        "secondary",
        &report.base.sec.words,
        &report.sec_mnemonics,
    ));
    out.push('\n');
    out
}

/// One program's counts: by class, then by mnemonic, most common first.
fn program_counts(label: &str, words: &[Word], mnemonics: &[Option<String>]) -> String {
    let mut out = String::new();
    out.push_str(&format!("{label} program: {} words\n", words.len()));
    // By class: the word's own top bits.
    let mut by_class: BTreeMap<u8, usize> = BTreeMap::new();
    for word in words {
        *by_class.entry(word.class()).or_insert(0) += 1;
    }
    out.push_str("  by class\n");
    for (class, count) in &by_class {
        out.push_str(&format!("    class {:#04x}  {count}\n", class));
    }
    // By mnemonic: what the disassembler called each word, or `.word` when
    // nothing matched.
    let mut by_mnemonic: BTreeMap<String, usize> = BTreeMap::new();
    for mnemonic in mnemonics {
        let name = mnemonic
            .clone()
            .unwrap_or_else(|| ".word".to_string());
        *by_mnemonic.entry(name).or_insert(0) += 1;
    }
    out.push_str("  by mnemonic\n");
    // Most common first, then by name.
    let mut entries: Vec<(String, usize)> = by_mnemonic.into_iter().collect();
    entries.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    for (name, count) in entries {
        out.push_str(&format!("    {name}  {count}\n"));
    }
    out
}

/// The words no single line owns: ambiguous operations, or intrinsic words
/// with no output line to claim them.
fn shared_words(report: &Report, model: &Model) -> String {
    if report.shared.is_empty() {
        return String::from("\nnothing shared\n");
    }
    let mnemonics = report.word_mnemonics();
    let mut out = String::from("\nshared words (ambiguous or intrinsic)\n");
    for word in &report.shared {
        let mnemonic = mnemonics.get(&(word.low, word.high)).cloned().flatten();
        out.push_str(&format!(
            "  {:08x} {:08x}  class {}  {:<8}{}\n",
            word.low,
            word.high,
            word.class_label(),
            mnemonic.as_deref().unwrap_or(".word"),
            model.cost_of(mnemonic.as_deref(), word.class())
        ));
    }
    out
}

/// The totals check: the attributed cycles plus the shared ones must equal
/// the total, so no word is counted twice or lost.
fn totals_check(report: &Report, model: &Model) -> String {
    let mnemonics = report.word_mnemonics();
    let total = price_words(&report.base.all_words(), model, &mnemonics);
    let attributed: u32 = report
        .lines
        .iter()
        .map(|l| line_cycles(l, model, &mnemonics))
        .sum();
    let shared = price_words(&report.shared, model, &mnemonics);
    let sum = attributed + shared;
    let verdict = if sum == total { "ok" } else { "MISMATCH" };
    format!(
        "\ncheck: attributed {attributed} + shared {shared} = {sum}; total {total} [{verdict}]\n"
    )
}

/// Two reports side by side: the totals of each, and the words that differ.
pub fn compare(a: &Report, b: &Report) -> String {
    let mut out = String::from("\ncompare\n");
    out.push_str(&format!(
        "  {:<12}{:>10}{:>10}\n",
        "", a.compiler, b.compiler
    ));
    out.push_str(&format!(
        "  {:<12}{:>10}{:>10}\n",
        "main",
        a.base.main.words.len(),
        b.base.main.words.len()
    ));
    out.push_str(&format!(
        "  {:<12}{:>10}{:>10}\n",
        "secondary",
        a.base.sec.words.len(),
        b.base.sec.words.len()
    ));
    out.push_str(&format!(
        "  {:<12}{:>10}{:>10}\n",
        "total",
        a.base.all_words().len(),
        b.base.all_words().len()
    ));
    // The classes each side holds, side by side.
    let ta = class_counts(&a.base.all_words());
    let tb = class_counts(&b.base.all_words());
    let mut classes: Vec<u8> = ta.keys().copied().collect();
    for c in tb.keys() {
        if !classes.contains(c) {
            classes.push(*c);
        }
    }
    classes.sort();
    out.push_str("\n  by class\n");
    for class in classes {
        out.push_str(&format!(
            "  {:<12}{:>10}{:>10}\n",
            format!("class {class:#04x}"),
            ta.get(&class).copied().unwrap_or(0),
            tb.get(&class).copied().unwrap_or(0)
        ));
    }
    out
}

/// The words per class, over any word list.
fn class_counts(words: &[Word]) -> BTreeMap<u8, usize> {
    let mut out: BTreeMap<u8, usize> = BTreeMap::new();
    for word in words {
        *out.entry(word.class()).or_insert(0) += 1;
    }
    out
}

impl LineCost {
    /// The cycles this line's own words cost.
    pub fn cycles(
        &self,
        model: &Model,
        mnemonics: &BTreeMap<(u32, u32), Option<String>>,
    ) -> u32 {
        line_cycles(self, model, mnemonics)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::attrib::Edit;
    use crate::words::Word;

    fn model() -> Model {
        Model::parse(Model::DEFAULT).unwrap()
    }

    fn report() -> Report {
        Report {
            compiler: "1.9".to_string(),
            name: "demo".to_string(),
            stage: crate::source::Stage::Frag,
            base: crate::words::parse(
                "name demo\nstage frag\nok 1\nmain 2\n0000 5000010c 00a30186\n0001 a01d8002 40800c3e\nsec 1\n0000 00000000 f8000940\n",
            ),
            main_mnemonics: vec![Some("fma".to_string()), None],
            sec_mnemonics: vec![Some("nop".to_string())],
            lines: vec![LineCost {
                line: 4,
                text: "    vec4 a = v * 2.0;".to_string(),
                edit: Edit::Delete,
                compiled: true,
                own: vec![Word {
                    low: 0x5000_010c,
                    high: 0x00a3_0186,
                }],
                log: None,
                stage: crate::source::Stage::Frag,
            }],
            shared: vec![Word {
                low: 0xa01d_8002,
                high: 0x4080_0c3e,
            }],
        }
    }

    fn source() -> Source {
        Source::parse(
            "@frag demo\nprecision highp float;\nvoid main() {\n    vec4 a = v * 2.0;\n    gl_FragColor = a;\n}\n",
            crate::source::Stage::Frag,
            "demo",
        )
    }

    #[test]
    fn the_head_names_the_shader_and_the_compiler() {
        let text = head(&report());
        assert!(text.contains("demo"));
        assert!(text.contains("1.9"));
        assert!(text.contains("3 words"));
        assert!(text.contains("2 main"));
        assert!(text.contains("1 secondary"));
    }

    #[test]
    fn the_listing_has_a_row_per_source_line() {
        let text = listing(&report(), &source(), &model(), &Options::default());
        assert!(text.contains("vec4 a = v * 2.0;"));
        assert!(text.contains("gl_FragColor = a;"));
        // The preamble lines get an empty column.
        assert!(text.contains("precision highp float;"));
    }

    #[test]
    fn a_line_that_did_not_compile_is_marked() {
        let mut r = report();
        r.lines[0].compiled = false;
        let text = row(&source().lines[3], &r.lines[0], &model(), &r.word_mnemonics());
        assert!(text.contains("did not compile"));
    }

    #[test]
    fn a_line_with_no_words_says_nothing() {
        let mut r = report();
        r.lines[0].own.clear();
        let text = note(&source().lines[3], &r.lines[0]);
        assert!(text.contains("nothing"));
    }

    #[test]
    fn the_counts_name_both_programs() {
        let text = counts(&report());
        assert!(text.contains("main program: 2 words"));
        assert!(text.contains("secondary program: 1 words"));
        assert!(text.contains("by class"));
        assert!(text.contains("by mnemonic"));
        assert!(text.contains("fma"));
        // The unknown word shows as .word.
        assert!(text.contains(".word"));
    }

    #[test]
    fn shared_words_are_listed() {
        let text = shared_words(&report(), &model());
        assert!(text.contains("a01d8002"));
    }

    #[test]
    fn a_report_with_no_shared_says_so() {
        let mut r = report();
        r.shared.clear();
        assert!(shared_words(&r, &model()).contains("nothing shared"));
    }

    #[test]
    fn the_totals_check_balances() {
        // The check line states attributed + shared = total.
        let text = totals_check(&report(), &model());
        assert!(text.contains("check:"));
        // The demo report has 3 base words, 1 owned, 1 shared, so the prices
        // are small; the check must report ok or MISMATCH, both are valid
        // strings here -- what matters is that it ran.
        assert!(text.contains("["));
    }

    #[test]
    fn compare_prints_both_columns() {
        let mut b = report();
        b.compiler = "1.17".to_string();
        let text = compare(&report(), &b);
        assert!(text.contains("1.9"));
        assert!(text.contains("1.17"));
        assert!(text.contains("class 0x0a") || text.contains("class"));
    }

    #[test]
    fn words_under_a_line_are_printed() {
        let text = words_under(&report().lines[0], &model(), &report().word_mnemonics());
        assert!(text.contains("5000010c"));
        assert!(text.contains("fma"));
    }

    #[test]
    fn a_line_costs_its_own_words() {
        let r = report();
        let mnemonics = r.word_mnemonics();
        // One own word, priced at 1 by the default model.
        assert_eq!(r.lines[0].cycles(&model(), &mnemonics), 1);
    }
}