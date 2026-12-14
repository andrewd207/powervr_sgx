//! An end-to-end test of the profiler on one small shader.
//!
//! The shader is `gl_FragColor = v * 2.0;`, which the 1.9 compiler turns into
//! three main-program words -- a multiply (`fmul`), a scheduling `nop`, and
//! the colour pack (`pck`) -- and no secondary program. Deleting the one
//! statement removes all three, so the line owns them and nothing is left
//! unattributed. These are the facts checked below, read off a run of the
//! tool by hand.
//!
//! The test runs the real compiler under qemu-arm and the real disassembler,
//! so it needs the sysroot, qemu and the built `usse2dis`. Where the
//! toolchain is not there it says so and passes rather than failing, so the
//! suite stays green on a machine that only has the sources.

use std::path::{Path, PathBuf};
use std::process::Command;

use usse2prof::compile::{self, Compiler};
use usse2prof::cost::Model;
use usse2prof::dis::Dis;
use usse2prof::profile::{self, Plan};
use usse2prof::source::{Source, Stage};
use usse2prof::words;

/// The shader under test: one statement, `v * 2.0` written to the colour.
const SHADER: &str = "\
@frag s_c
precision highp float;
varying vec4 v;
void main() {
    gl_FragColor = v * 2.0;
}
";

/// Find the repository root by walking up from the crate for a `firmware/`.
fn find_root() -> Option<PathBuf> {
    let mut dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    for _ in 0..10 {
        if dir.join("firmware").is_dir() {
            return Some(dir);
        }
        if !dir.pop() {
            break;
        }
    }
    None
}

/// Whether the 1.9 toolchain is installed: the sysroot and the disassembler.
fn toolchain_ready(root: &Path) -> Option<Dis> {
    let sysroot = root.join("firmware/work/usse2/sysroot/usse2c");
    if !sysroot.is_file() {
        eprintln!("integration: skip, no 1.9 sysroot at {}", sysroot.display());
        return None;
    }
    if Command::new("qemu-arm").arg("--version").output().is_err() {
        eprintln!("integration: skip, qemu-arm is not on PATH");
        return None;
    }
    let base = root.join("src/powervr_sgx-stage5/tools/usse2/dis-qwen");
    let bin = base.join("usse2dis/target/debug/usse2dis");
    let defs = base.join("usse2.def");
    if !bin.is_file() || !defs.is_file() {
        eprintln!("integration: skip, no disassembler at {}", bin.display());
        return None;
    }
    Some(Dis { bin, defs })
}

#[test]
fn a_small_shader_profiles_to_the_words_it_should() {
    let Some(root) = find_root() else {
        eprintln!("integration: skip, no repository root found");
        return;
    };
    let Some(dis) = toolchain_ready(&root) else {
        return;
    };

    // The run's own directory, under the lab's run area, as the tool uses it.
    let dir = root.join("firmware/work/usse2/lab/prof/run/integration");
    let _ = std::fs::create_dir_all(&dir);

    let compiler = Compiler::find("1.9").expect("1.9 is a known compiler");
    let source = Source::parse(SHADER, Stage::Frag, "s_c");
    let plan = Plan {
        compiler: &compiler,
        dis: &dis,
        root: &root,
        dir: &dir,
    };

    let report = profile::profile(&plan, &source, SHADER)
        .expect("the shader compiles and the report builds");

    // The shader folds to three main-program words and no secondary.
    assert_eq!(report.base.main.words.len(), 3, "main program holds 3 words");
    assert_eq!(report.base.sec.words.len(), 0, "no secondary program");

    // The words are a multiply, a scheduling nop and the colour pack.
    let mut mnemonics: Vec<String> = report
        .main_mnemonics
        .iter()
        .filter_map(|m| m.clone())
        .collect();
    mnemonics.sort();
    assert_eq!(mnemonics, vec!["fmul", "nop", "pck"], "the words decode");

    // One statement, and it owns all three: nothing shared, nothing lost.
    assert_eq!(report.lines.len(), 1, "one candidate line");
    let line = &report.lines[0];
    assert!(line.compiled, "the variant compiled");
    assert_eq!(line.own.len(), 3, "the line owns all three words");
    assert!(line.shared.is_empty(), "nothing is shared");
    assert!(report.unattributed.is_empty(), "nothing left unattributed");

    // The default cost model prices each word at one, so the line costs 3.
    let model = Model::parse(Model::DEFAULT).expect("the default model parses");
    let total: u32 = report
        .lines
        .iter()
        .map(|l| {
            let mnemonics = report.word_mnemonics();
            usse2prof::report::line_cycles(l, &model, &mnemonics)
        })
        .sum();
    assert_eq!(total, 3, "three words at one cycle each");

    // The output file the compiler left parses to the same words the report
    // holds, so the reader and the profiler agree.
    let out = compile::output_path(&dir.join("base/out"), "s_c");
    let from_file = words::Output::load(&out).expect("the output file reads");
    assert_eq!(from_file.main.words.len(), 3);
}