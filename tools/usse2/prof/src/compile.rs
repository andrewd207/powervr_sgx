// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Joseph Telaak
//! Running the stock compiler, and the compilers there are.
//!
//! One compile is one process that leaves `OUTDIR/NAME.txt` per shader. The
//! 1.9 compiler (the tablet's own, Android user space) is run through
//! `tools/usse2/run.sh`, which sets up qemu-arm and the library path for
//! it. The newer TI compilers are glibc builds whose harness is not under
//! the sysroot, so they are run with qemu-arm directly.
//!
//! The tool runs one shader at a time: a corpus file holds several, and each
//! variant needs its own run, so the source is written to a file of one
//! shader and the run is given that.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use crate::source::{Source, Stage};
use crate::words::Output;

/// One compiler the tool knows.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Compiler {
    /// The version's name: `1.9`, `1.17`, `1.14`.
    pub version: &'static str,
    /// Where its sysroot is, relative to the repository's work directory.
    pub sysroot: &'static str,
    /// How the compiler is started.
    pub kind: Sysroot,
}

/// The two shapes of sysroot the compilers run against, and the command each
/// one needs.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Sysroot {
    /// Android user space: run through `tools/usse2/run.sh`, which knows the
    /// loader and library path.
    Android,
    /// glibc armhf: run with qemu-arm against the harness binary, which the
    /// run.sh script does not know about.
    Glibc {
        /// The harness binary, relative to the repository's work directory.
        bin: &'static str,
    },
}

/// The compilers, in the order `--compiler` takes them.
///
/// The 1.9 compiler is the one the profiler profiles by default; the TI ones
/// are there for `--compiler` and `--compare`.
pub const COMPILERS: [Compiler; 3] = [
    Compiler {
        version: "1.9",
        sysroot: "firmware/work/usse2/sysroot",
        kind: Sysroot::Android,
    },
    Compiler {
        version: "1.17",
        sysroot: "firmware/work/usse2-ti/sysroot-1.17",
        kind: Sysroot::Glibc {
            bin: "firmware/work/usse2-ti/bin/uc1717",
        },
    },
    Compiler {
        version: "1.14",
        sysroot: "firmware/work/usse2-ti/sysroot-1.14",
        kind: Sysroot::Glibc {
            bin: "firmware/work/usse2-ti/bin/uc1414",
        },
    },
];

impl Compiler {
    /// Find a compiler by its version's name.
    pub fn find(version: &str) -> Result<Compiler, String> {
        COMPILERS
            .iter()
            .find(|c| c.version == version)
            .cloned()
            .ok_or_else(|| format!("'{version}' is not a compiler (1.9, 1.17 or 1.14)"))
    }
}

/// The path of `run.sh`, the 1.9 compiler's runner, under the checkout.
///
/// The stock runner lives at `<checkout>/tools/usse2/run.sh`.
pub fn run_script(root: &Path) -> PathBuf {
    crate::sgx_dir(root).join("tools/usse2/run.sh")
}

/// Where the compilers' work goes: one directory per run, under the
/// repository's firmware work area.
pub const LAB: &str = "firmware/work/usse2/lab/prof";

/// One compile: the source file, the output directory, and what came of it.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Run {
    /// Whether the harness exited cleanly.
    pub ok: bool,
    /// What it wrote to standard error.
    pub stderr: String,
}

/// Run one compiler over one shader.
///
/// `source` is a file holding exactly one shader; `outdir` receives
/// `NAME.txt`. The compiler's own exit code is not trusted: the glibc builds
/// crash after the last shader, so the output file is the answer.
pub fn compile(compiler: &Compiler, root: &Path, source: &Path, outdir: &Path) -> Run {
    let _ = fs::create_dir_all(outdir);
    let output = match compiler.kind {
        Sysroot::Android => Command::new("sh")
            .arg(run_script(root))
            .arg(compiler_sysroot(compiler, root))
            .arg(source)
            .arg(outdir)
            .output(),
        Sysroot::Glibc { bin } => Command::new("qemu-arm")
            .arg("-L")
            .arg(compiler_sysroot(compiler, root))
            .arg(root.join(bin))
            .arg(source)
            .arg(outdir)
            .output(),
    };
    match output {
        Ok(out) => Run {
            ok: out.status.success(),
            stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
        },
        Err(e) => Run {
            ok: false,
            stderr: format!("cannot start the compiler: {e}"),
        },
    }
}

/// The sysroot a compiler runs against, made absolute.
pub fn compiler_sysroot(compiler: &Compiler, root: &Path) -> PathBuf {
    root.join(compiler.sysroot)
}

/// Write one shader's source to a file in the run's directory.
///
/// The harness reads a whole corpus file and compiles each `@frag`/`@vert`
/// section, so a variant is written as a file of one shader with the same
/// header the original had.
pub fn write_variant(dir: &Path, name: &str, text: &str) -> Result<PathBuf, String> {
    let _ = fs::create_dir_all(dir);
    let path = dir.join(format!("{name}.glsl"));
    fs::write(&path, text).map_err(|e| format!("cannot write {}: {e}", path.display()))?;
    Ok(path)
}

/// The output file a shader's compile leaves.
pub fn output_path(outdir: &Path, name: &str) -> PathBuf {
    outdir.join(format!("{name}.txt"))
}

/// Read one variant's output, or nothing when the file is not there.
pub fn read_output(outdir: &Path, name: &str) -> Result<Output, String> {
    Output::load(&output_path(outdir, name))
}

/// The directory a run keeps its variants in.
pub fn run_dir(lab: &Path, stamp: &str) -> PathBuf {
    lab.join(stamp)
}

/// A unique-enough name for a run's directory: the time and the process id,
/// which together never repeat on one machine.
pub fn stamp() -> String {
    use std::time::{SystemTime, UNIX_EPOCH};
    let secs = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    format!("run-{secs}-{}", std::process::id())
}

/// Whether a compiler is one of the known versions.
pub fn is_known(version: &str) -> bool {
    COMPILERS.iter().any(|c| c.version == version)
}

/// The header line a shader's source needs, added when the file has none.
pub fn shader_header(stage: Stage, name: &str) -> String {
    format!("@{} {name}", stage.name())
}

/// The text of a shader's source, with the header added when it is missing.
///
/// A corpus file's shaders start with `@frag NAME`; a file of one shader often
/// does not, and the harness needs the line to know the stage and the name.
pub fn with_header(text: &str, stage: Stage, name: &str) -> String {
    if text.lines().any(|l| {
        l.trim_start().starts_with("@frag ") || l.trim_start().starts_with("@vert ")
    }) {
        return text.to_string();
    }
    format!("{}\n{}", shader_header(stage, name), text)
}

/// The shader name a source file carries, from its header or its file name.
pub fn shader_name(text: &str, fallback: &str) -> String {
    for line in text.lines() {
        let trimmed = line.trim();
        if let Some(rest) = trimmed
            .strip_prefix("@frag ")
            .or_else(|| trimmed.strip_prefix("@vert "))
        {
            let name = rest.split_whitespace().next().unwrap_or("");
            if !name.is_empty() {
                return name.to_string();
            }
        }
    }
    fallback.to_string()
}

/// The source of one shader, for a variant's compile.
///
/// `keep` is the 1-based number of the line to drop; `replace` swaps one
/// line's text for another. With no replacement the line simply goes.
pub fn variant_source(base: &Source, keep: usize, replace: Option<(usize, String)>) -> String {
    let mut out = String::new();
    for (i, line) in base.lines.iter().enumerate() {
        if i + 1 == keep {
            // The line is dropped.
            continue;
        }
        // A replaced line takes the new text; every other line keeps its own.
        let text = match &replace {
            Some((at, text)) if *at == i + 1 => text.clone(),
            _ => line.text.clone(),
        };
        out.push_str(&text);
        out.push('\n');
    }
    out
}

/// The neutralised source: one line substituted, plus the uniform it needs.
///
/// The line at `line` (1-based) takes `neutral.text`; the uniform
/// `neutral.decl` is inserted at global scope, after the shader's `precision`
/// statement (or after the header when there is none). It must be at global
/// scope and after precision is defined, so the types it names are legal;
/// the header must stay the first line, because the harness reads
/// `@frag NAME` / `@vert NAME` there to name the shader and stage. A
/// `neutral` with no declaration (an untouched plain declaration) only swaps
/// the line.
pub fn neutralised_source(base: &Source, line: usize, neutral: &crate::neutral::Neutral) -> String {
    let mut out = String::new();
    // Where the declaration goes: after the precision statement, or after the
    // header when there is none. `usize::MAX` means nowhere (no declaration).
    let decl_after = if neutral.decl.is_empty() {
        usize::MAX
    } else {
        base.lines
            .iter()
            .position(|l| l.text.trim_start().starts_with("precision"))
            .unwrap_or(0)
    };
    for (i, l) in base.lines.iter().enumerate() {
        let text = if i + 1 == line {
            &neutral.text
        } else {
            &l.text
        };
        out.push_str(text);
        out.push('\n');
        if i == decl_after {
            out.push_str(&neutral.decl);
            out.push('\n');
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_compiler_is_found_by_its_version() {
        assert_eq!(Compiler::find("1.9").unwrap().version, "1.9");
        assert_eq!(Compiler::find("1.17").unwrap().version, "1.17");
        assert!(Compiler::find("2.0").is_err());
    }

    #[test]
    fn the_compilers_have_their_own_sysroots() {
        for c in &COMPILERS {
            assert!(!c.sysroot.is_empty());
            assert!(c.sysroot.starts_with("firmware/work/"));
        }
    }

    #[test]
    fn a_header_is_added_when_it_is_missing() {
        let text = "precision highp float;\nvoid main() {}\n";
        let out = with_header(text, Stage::Frag, "demo");
        assert!(out.starts_with("@frag demo\n"));
    }

    #[test]
    fn an_existing_header_is_left_alone() {
        let text = "@vert demo\nvoid main() {}\n";
        assert_eq!(with_header(text, Stage::Frag, "other"), text);
    }

    #[test]
    fn a_name_comes_from_the_header_or_the_file() {
        assert_eq!(shader_name("@frag demo\n", "x"), "demo");
        assert_eq!(shader_name("void main() {}\n", "x"), "x");
    }

    #[test]
    fn a_stamp_names_the_run() {
        let s = stamp();
        assert!(s.starts_with("run-"));
    }

    #[test]
    fn a_variant_keeps_every_line_but_one() {
        let src = Source::parse(
            "@frag demo\nvoid main() {\n  gl_FragColor = vec4(1.0);\n}\n",
            Stage::Frag,
            "demo",
        );
        let out = variant_source(&src, 3, None);
        assert!(!out.contains("gl_FragColor"));
        assert!(out.contains("void main()"));
    }

    #[test]
    fn a_variant_replaces_one_line() {
        let src = Source::parse(
            "@frag demo\nvoid main() {\n  gl_FragColor = vec4(1.0);\n}\n",
            Stage::Frag,
            "demo",
        );
        let out = variant_source(&src, 0, Some((3, "  gl_FragColor = vec4(0.0);".to_string())));
        assert!(out.contains("vec4(0.0)"));
        assert!(!out.contains("vec4(1.0)"));
    }

    #[test]
    fn the_run_directory_is_under_the_lab() {
        let lab = Path::new("/x/firmware/work/usse2/lab/prof");
        let dir = run_dir(lab, "run-1-2");
        assert_eq!(dir, PathBuf::from("/x/firmware/work/usse2/lab/prof/run-1-2"));
    }
}