// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! An end-to-end test of the profiler on the chained shader the coordinator
//! supplied as `p.glsl`.
//!
//! ```glsl
//! vec4 t = a * u;
//! float d = dot(t, a);
//! vec4 r = fract(t) + vec4(d);
//! gl_FragColor = r;
//! ```
//!
//! The 1.9 compiler turns this into seven main-program words -- an `fmul`, an
//! `fdp4`, an `ffract`, an `fadd`, a scheduling `nop`, and two `pck`s (one for
//! the `vec4(d)` conversion, one for the output) -- and no secondary program.
//! Each line's right-hand side is neutralised by substitution with a fresh
//! uniform, and the operations that disappear are attributed by the most
//! specific remover, so:
//!
//! - line 1 (`t = a * u`) owns the `fmul`;
//! - line 2 (`d = dot(t, a)`) owns the `fdp4`;
//! - line 3 (`r = fract(t) + vec4(d)`) owns the `ffract`, the `fadd`, the
//!   `nop` and the conversion `pck`;
//! - the output line (`gl_FragColor = r`) owns the output `pck`.
//!
//! The output pack is attributed to the gl_FragColor line, not left shared:
//! it is the shader's defining write, and nothing neutralises the output
//! line, so the pack survives every variant and falls to it as leftover.
//!
//! The test runs the real compiler under qemu-arm and the real disassembler,
//! so it needs the sysroot, qemu and the built `usse2dis`. Where the
//! toolchain is not there it says so and passes rather than failing, so the
//! suite stays green on a machine that only has the sources.

use std::path::{Path, PathBuf};
use std::process::Command;

use usse2prof::compile::Compiler;
use usse2prof::cost::Model;
use usse2prof::dis::Dis;
use usse2prof::profile::{self, Plan, Report};
use usse2prof::report::{self, Options};
use usse2prof::source::{Source, Stage};

/// The shader under test, with the header the tool would add.
const SHADER: &str = "\
@frag p
precision highp float;
varying vec4 a; uniform vec4 u;
void main() {
  vec4 t = a * u;
  float d = dot(t, a);
  vec4 r = fract(t) + vec4(d);
  gl_FragColor = r;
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

/// Find the powervr_sgx checkout by walking up from the crate for
/// `tools/usse2/run.sh`.
fn find_sgx_root() -> Option<PathBuf> {
    let mut dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    for _ in 0..10 {
        if dir.join("tools/usse2/run.sh").is_file() {
            return Some(dir);
        }
        if !dir.pop() {
            break;
        }
    }
    None
}

/// Whether the 1.9 toolchain is installed: the sysroot, qemu and the
/// disassembler.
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
    let Some(sgx) = find_sgx_root() else {
        eprintln!("integration: skip, no powervr_sgx checkout found");
        return None;
    };
    let base = sgx.join("tools/usse2/usse2dis");
    let bin = base.join("usse2dis/target/debug/usse2dis");
    let defs = base.join("usse2.def");
    if !bin.is_file() || !defs.is_file() {
        eprintln!("integration: skip, no disassembler at {}", bin.display());
        return None;
    }
    Some(Dis { bin, defs })
}

/// The mnemonics of one line's own words, in order.
fn line_mnemonics(report: &Report, line: usize) -> Vec<String> {
    let mnemonics = report.word_mnemonics();
    report
        .lines
        .iter()
        .find(|l| l.line == line)
        .map(|l| {
            l.own
                .iter()
                .map(|w| {
                    mnemonics
                        .get(&(w.low, w.high))
                        .cloned()
                        .flatten()
                        .unwrap_or_else(|| ".word".to_string())
                })
                .collect()
        })
        .unwrap_or_default()
}

#[test]
fn the_chained_shader_attributes_each_operation_to_its_line() {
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
    let source = Source::parse(SHADER, Stage::Frag, "p");
    let plan = Plan {
        compiler: &compiler,
        dis: &dis,
        root: &root,
        dir: &dir,
    };

    let report = profile::profile(&plan, &source, SHADER)
        .expect("the shader compiles and the report builds");

    // Seven main-program words, no secondary.
    assert_eq!(report.base.main.words.len(), 7, "main program holds 7 words");
    assert_eq!(report.base.sec.words.len(), 0, "no secondary program");

    // The line that multiplies owns the fmul; the dot owns the fdp4; the
    // fract-plus-add owns the ffract and the fadd.
    let line1 = line_mnemonics(&report, 5);
    assert!(line1.contains(&"fmul".to_string()), "line 1 owns fmul: {line1:?}");
    let line2 = line_mnemonics(&report, 6);
    assert!(line2.contains(&"fdp4".to_string()), "line 2 owns fdp4: {line2:?}");
    let line3 = line_mnemonics(&report, 7);
    assert!(
        line3.contains(&"ffract".to_string()),
        "line 3 owns ffract: {line3:?}"
    );
    assert!(
        line3.contains(&"fadd".to_string()),
        "line 3 owns fadd: {line3:?}"
    );

    // The output line owns a pack.
    let output_line = line_mnemonics(&report, 8);
    assert!(
        output_line.contains(&"pck".to_string()),
        "the output line owns a pack: {output_line:?}"
    );

    // The totals check: attributed plus shared equals the total, so nothing
    // is counted twice or lost. The report prints it; check it reads ok.
    let model = Model::parse(Model::DEFAULT).expect("the default model parses");
    let rendered = report::render(&report, &source, &model, &Options::default());
    assert!(
        rendered.contains("check: attributed 7 + shared 0 = 7; total 7 [ok]"),
        "the totals check must balance: {rendered}"
    );
}