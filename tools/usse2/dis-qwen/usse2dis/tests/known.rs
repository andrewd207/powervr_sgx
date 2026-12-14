//! Integration tests: the real binary over the page's known words, and over a
//! run of unknown words.
//!
//! Both drive cargo's built binary through its command line, so they check the
//! whole tool -- the definitions file, the decoder and the renderer -- and not
//! one module on its own.

use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Command;

/// What one run of the binary produced.
struct Run {
    /// Whether the binary exited cleanly.
    ok: bool,
    /// Its standard output.
    stdout: String,
    /// Its standard error.
    stderr: String,
}

/// Run the binary over `input`, with or without `--stats`.
fn run(input: &str, stats: bool) -> Run {
    run_with(input, stats, &defs_path())
}

/// Run the binary over `input` against one definitions file.
fn run_with(input: &str, stats: bool, defs: &Path) -> Run {
    let mut command = Command::new(binary());
    if stats {
        command.arg("--stats");
    }
    command
        .args(["--defs", defs.to_str().unwrap()])
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped());

    let mut child = command.spawn().expect("cannot run the binary");
    child
        .stdin
        .take()
        .expect("no stdin")
        .write_all(input.as_bytes())
        .expect("cannot write stdin");
    let out = child.wait_with_output().expect("cannot wait for the binary");
    Run {
        ok: out.status.success(),
        stdout: String::from_utf8_lossy(&out.stdout).into_owned(),
        stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
    }
}

/// The path of the binary cargo built for these tests.
fn binary() -> PathBuf {
    Path::new(env!("CARGO_BIN_EXE_usse2dis")).to_path_buf()
}

/// The definitions file that sits beside the crate.
fn defs_path() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../usse2.def")
}

/// The known words, which live in the tool folder's own tests directory.
fn known_path() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../tests/known.txt")
}

/// Every known word must print the line the page settles it to.
#[test]
fn known_words_print_their_page_lines() {
    let text = std::fs::read_to_string(known_path())
        .expect("cannot read tests/known.txt");

    // Each line is 'IDX LOW HIGH => the expected output line'.
    let mut cases = Vec::new();
    for line in text.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let (input, expected) = trimmed
            .split_once("=>")
            .unwrap_or_else(|| panic!("line has no '=>': {trimmed}"));
        cases.push((input.trim().to_string(), expected.trim().to_string()));
    }
    // The task asks for at least ten words built by hand.
    assert!(cases.len() >= 10, "only {} known words", cases.len());

    let input: String = cases
        .iter()
        .map(|(left, _)| format!("{left}\n"))
        .collect::<Vec<_>>()
        .concat();
    let run = run(&input, false);
    assert!(run.ok, "the binary failed: {}", run.stderr);
    let printed: Vec<&str> = run.stdout.lines().collect();
    assert_eq!(
        printed.len(),
        cases.len(),
        "the binary printed {} lines for {} words",
        printed.len(),
        cases.len()
    );
    for (i, (left, expected)) in cases.iter().enumerate() {
        assert_eq!(
            printed[i], *expected,
            "word {left} decoded wrong:\n  expected {expected}\n  got      {}",
            printed[i]
        );
    }
}

/// A known word, two unknown words, then a known word: the run is reported
/// once, and the stream carries on to the instruction it resynced on.
#[test]
fn a_run_of_unknown_words_resyncs() {
    // The first and last are the page's nop and br. The middle two are class
    // 0x02 and 0x06 words, classes the definitions file covers with no form,
    // so nothing matches them.
    let input = "\
0 00000000 f8000140
1 12345678 10803001
2 9abcdef0 30803001
3 00000006 f9000040
";
    let run = run(input, false);
    assert!(run.ok, "the binary failed: {}", run.stderr);
    let lines: Vec<&str> = run.stdout.lines().collect();
    assert_eq!(lines.len(), 5, "got:\n{}", run.stdout);

    // The two unknown words print as .word, each with its class.
    assert_eq!(lines[1], ".word 12345678 10803001 ; class 0x02");
    assert_eq!(lines[2], ".word 9abcdef0 30803001 ; class 0x06");
    // One summary line, before the instruction the stream landed on.
    assert_eq!(lines[3], "; 2 unknown words, resync at IDX 3 br");
    // And the walk went on: the br still decodes.
    assert!(
        lines[4].starts_with("3  00000006 f9000040  br "),
        "{}",
        lines[4]
    );
}

/// A run that reaches the end of the input still gets its summary.
#[test]
fn a_trailing_run_is_reported() {
    let input = "\
0 00000000 f8000140
1 12345678 10803001
2 9abcdef0 30803001
";
    let run = run(input, false);
    assert!(run.ok, "the binary failed: {}", run.stderr);
    let lines: Vec<&str> = run.stdout.lines().collect();
    assert_eq!(lines.len(), 4, "got:\n{}", run.stdout);
    assert_eq!(lines[3], "; 2 unknown words, resync at end of input");
}

/// --stats counts the runs and the longest one.
#[test]
fn stats_count_the_runs() {
    let input = "\
0 00000000 f8000140
1 12345678 10803001
2 9abcdef0 30803001
3 00000006 f9000040
";
    let run = run(input, true);
    assert!(run.ok, "the binary failed: {}", run.stderr);
    let text = &run.stdout;
    assert!(text.contains(";   unknown runs 1, longest 2"), "{text}");
    assert!(text.contains(";   .word 2"), "{text}");
    assert!(text.contains(";   class 0x02 1"), "{text}");
    assert!(text.contains(";   class 0x06 1"), "{text}");
}

/// A signed immediate prints with its minus, and a bank the table has no name
/// for prints its number.
///
/// The page gives USSE2 no signed immediate and no bank outside the three it
/// encodes, so these two are checked against a definitions file of their own
/// rather than forced into usse2.def, where they would claim an encoding the
/// page does not settle.
#[test]
fn a_signed_immediate_and_an_unknown_bank() {
    let defs = "\
bank demo 0 r
bank demo 1 o
bank demo 2 pa
bank demo 3 sa
demo h27-31=0x0a dst:reg:bank=h0-1,num=l21-27,table=demo:c \
step:l7-15:imm-s:c src:reg:bank=h2-4,num=l0-6,table=demo:c
";
    let path = std::env::temp_dir().join("usse2dis-kinds.def");
    std::fs::write(&path, defs).expect("cannot write the test definitions");

    // dst bank 1 is o with number 4; step is -3 over 9 bits; src's bank field
    // is 3 bits wide but the table names only 0-3, so 5 has no name.
    let run = run_with("0 0080fe84 50000015\n", false, &path);
    let _ = std::fs::remove_file(&path);
    assert!(run.ok, "the binary failed: {}", run.stderr);
    let line = run.stdout.lines().next().expect("no output");
    assert!(
        line.contains(" o4, #-3, bank5:4"),
        "the kinds did not render: {line}"
    );
}
