//! End-to-end checks: run the built `usse2dis` and compare its lines.
//!
//! `tests/known.txt` holds words built by hand from the page's descriptions,
//! each with the exact line it must print.

use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

fn crate_dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn run_dis(input: &str, extra: &[&str]) -> String {
    let mut child = Command::new(env!("CARGO_BIN_EXE_usse2dis"))
        .current_dir(crate_dir())
        .args(extra)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn usse2dis");
    use std::io::Write;
    child.stdin.take().unwrap().write_all(input.as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    assert!(out.status.success(), "stderr: {}", String::from_utf8_lossy(&out.stderr));
    String::from_utf8(out.stdout).unwrap()
}

/// `tests/known.txt`: half before `|`, expected line after it.
fn known() -> Vec<(String, String)> {
    let text = std::fs::read_to_string(Path::new(&crate_dir()).join("tests/known.txt")).unwrap();
    let mut cases = Vec::new();
    for line in text.lines() {
        // Comments carry a `|` too (the line-numbered errors do); cases start with a digit.
        if !line.starts_with(|c: char| c.is_ascii_digit()) {
            continue;
        }
        let Some((left, right)) = line.split_once(" | ") else { continue };
        cases.push((left.trim().to_string(), right.trim_end().to_string()));
    }
    cases
}

#[test]
fn every_known_word_prints_its_line() {
    let cases = known();
    assert!(cases.len() >= 10, "tests/known.txt needs at least ten words, has {}", cases.len());
    // Only the words: the file's own lines carry the expected text after `|`.
    // Both forms build a proper `IDX LOW HIGH` line (`lines()` would break
    // the lines differently in some tools; `split('\n')` is the safe one).
    let input: String = cases.iter().map(|(w, _)| format!("{w}\n")).collect();
    let input: String = input.split('\n').map(|l| format!("{l}\n")).collect();
    let got = run_dis(&input, &[]);
    let lines: Vec<&str> = got.lines().collect();
    assert_eq!(lines.len(), cases.len());
    for ((word, want), line) in cases.iter().zip(lines) {
        assert_eq!(line.trim_end(), want, "word {word}");
    }
}

#[test]
fn nop_end_is_in_the_known_set() {
    // The page settles h18 on the hardware as the nop that ends a program.
    assert!(known().iter().any(|(w, l)| w == "0     00000000 f8040140" && l.contains("nop end=1")));
}

#[test]
fn unknown_run_resyncs() {
    // The known nop, two unknown words (classes 0x04 and 0x10, which the table
    // has no form for), then the known shr: two .word lines, then one resync
    // note naming the word the scan picks up at.
    let input = "\
0 00000000 f8040140
1 00000000 20000000
2 00000000 80000000
3 60000000 68000000
";
    let got = run_dis(input, &[]);
    assert_eq!(
        got,
        "0      00000000 f8040140  nop end=1, pred=0~, skipinv=0~, nosched=0~, syncs=0~ raw[l0-31]=0x0 raw[h0-5]=0x0 raw[h9-10]=0x0 raw[h12-17]=0x0 raw[h19]=0x0
1      00000000 20000000  .word 00000000 20000000 ; class 0x04
2      00000000 80000000  .word 00000000 80000000 ; class 0x10
; 2 unknown words, resync at 3 shr
3      60000000 68000000  shr dst=0, src1=128~, src2=256~, showinv=0~, partial=0?, rot=0~, pred=0~, skipinv=0~, nosched=0~, syncs=0~, end=0, rpt=0 raw[l14-20]=0x0 raw[h4-5]=0x0 raw[h21]=0x0
"
    );
}

#[test]
fn stats_counts_runs_and_classes() {
    let input = "\
0 00000000 f8040140
1 00000000 80000000
2 00000000 80000000
3 60000000 68000000
";
    let got = run_dis(input, &["--stats"]);
    assert!(got.contains("words:           4"), "{got}");
    assert!(got.contains("fully covered:   0"), "{got}");
    assert!(got.contains("unknown (.word): 2"), "{got}");
    assert!(got.contains("unknown runs:    1"), "{got}");
    assert!(got.contains("0x1f: 1"), "{got}");
    assert!(got.contains("0x10: 2"), "{got}");
}

#[test]
fn lab_file_reads_only_its_main_program() {
    // The compiler's lab output: `main N` then N `IDX LOW HIGH` lines, then
    // param/hdr tables the disassembler must not read.
    let dir = std::env::temp_dir().join(format!("usse2dis-test-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let f = dir.join("vfma_aa.txt");
    std::fs::write(
        &f,
        "name vfma_aa\nstage vert\nok 1\nmain 2\n0000 a0000084 00a09185\n0001 a0403045 00a09185\nsec 0\nparam 000 00020104 00000040\n",
    )
    .unwrap();
    let out = Command::new(env!("CARGO_BIN_EXE_usse2dis"))
        .current_dir(crate_dir())
        .arg(&f)
        .output()
        .unwrap();
    std::fs::remove_dir_all(&dir).ok();
    assert!(out.status.success());
    let got = String::from_utf8(out.stdout).unwrap();
    assert_eq!(got.lines().count(), 2, "{got}");
    assert!(got.starts_with("0000   a0000084 00a09185  fmadd src=0~"), "{got}");
}
