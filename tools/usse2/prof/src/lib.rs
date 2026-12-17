// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! usse2prof: a static cost estimate for a SGX544 shader, by line
//! neutralisation.
//!
//! GLSL in, an estimate of cycles per source line out. The tool compiles the
//! shader with the stock compiler, decodes its words with `usse2dis`, then
//! compiles it once per statement line with that line neutralised -- its
//! right-hand side substituted by a fresh uniform -- and the operations that
//! disappear belong to the line that went. The cost model (`usse2.cost`)
//! prices each word; the report is the source with a cycles column beside
//! it, plus per-program counts and a totals check.
//!
//! Everything here is on the PC: the compilers run under qemu-arm and the
//! disassembler is the `usse2dis` binary under `usse2dis/`.

pub mod attrib;
pub mod compile;
pub mod cost;
pub mod dis;
pub mod neutral;
pub mod profile;
pub mod report;
pub mod source;
pub mod words;

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use compile::Compiler;
use cost::Model;
use dis::Dis;
use profile::Plan;
use source::Stage;

/// What the command line asked for.
#[derive(Debug, Default)]
pub struct Args {
    /// The compiler's version.
    pub compiler: String,
    /// The shader's stage.
    pub stage: Stage,
    /// Show the words and their disassembly under each line.
    pub words: bool,
    /// The definitions file, when one was named.
    pub defs: Option<PathBuf>,
    /// The disassembler binary, when one was named.
    pub dis: Option<PathBuf>,
    /// The cost file, when one was named.
    pub cost: Option<PathBuf>,
    /// Where the repository's work directory is.
    pub root: Option<PathBuf>,
    /// Where the run's own files go.
    pub lab: Option<PathBuf>,
    /// Two compilers to profile side by side.
    pub compare: Vec<String>,
    /// The shader to profile.
    pub input: Option<PathBuf>,
}

/// Parse the command line.
pub fn parse_args(argv: &[String]) -> Result<Args, String> {
    let mut args = Args {
        compiler: compile::COMPILERS[0].version.to_string(),
        stage: Stage::Frag,
        ..Default::default()
    };
    let mut i = 1;
    while i < argv.len() {
        match argv[i].as_str() {
            "--words" => args.words = true,
            "--compiler" => {
                i += 1;
                args.compiler = value(argv, i, "--compiler")?;
            }
            "--stage" => {
                i += 1;
                args.stage = Stage::from_name(&value(argv, i, "--stage")?)?;
            }
            "--defs" => {
                i += 1;
                args.defs = Some(PathBuf::from(value(argv, i, "--defs")?));
            }
            "--dis" => {
                i += 1;
                args.dis = Some(PathBuf::from(value(argv, i, "--dis")?));
            }
            "--cost" => {
                i += 1;
                args.cost = Some(PathBuf::from(value(argv, i, "--cost")?));
            }
            "--root" => {
                i += 1;
                args.root = Some(PathBuf::from(value(argv, i, "--root")?));
            }
            "--lab" => {
                i += 1;
                args.lab = Some(PathBuf::from(value(argv, i, "--lab")?));
            }
            "--compare" => {
                i += 1;
                let first = value(argv, i, "--compare")?;
                i += 1;
                let second = value(argv, i, "--compare")?;
                args.compare = vec![first, second];
            }
            "--help" | "-h" => {
                print_usage();
                return Err(String::new());
            }
            other if other.starts_with('-') => {
                return Err(format!("unknown option '{other}'"));
            }
            other => {
                if args.input.is_some() {
                    return Err("only one shader file may be named".to_string());
                }
                args.input = Some(PathBuf::from(other));
            }
        }
        i += 1;
    }
    if args.input.is_none() {
        return Err("no shader file was named".to_string());
    }
    Ok(args)
}

/// Read the value of an option that needs one.
fn value(argv: &[String], i: usize, name: &str) -> Result<String, String> {
    argv.get(i)
        .cloned()
        .ok_or_else(|| format!("{name} needs a value"))
}

/// Print how to run the tool.
pub fn print_usage() {
    println!("usage: usse2prof [options] GLSL");
    println!();
    println!("  --compiler V   the compiler to use: 1.9 (default), 1.17 or 1.14");
    println!("  --stage S      the shader's stage: frag (default) or vert");
    println!("  --words        the words and their disassembly under each line");
    println!("  --defs FILE    the instruction forms (default: usse2dis/usse2.def)");
    println!("  --dis FILE     the usse2dis binary (default: usse2dis's debug build)");
    println!("  --cost FILE    the cost model (default: usse2.cost beside the tool)");
    println!("  --root DIR     the repository's work directory (default: found from the tool)");
    println!("  --lab DIR      where this run's files go (default: firmware/work/usse2/lab/prof/run)");
    println!("  --compare A B  profile with two compilers and print the totals side by side");
    println!();
    println!("A GLSL file holds one shader, with or without a '@frag NAME' header.");
    println!("Each statement line of main() is compiled once with that line neutralised");
    println!("(its right-hand side replaced by a fresh uniform); the operations that");
    println!("disappear are that line's.");
}

/// The tool's own directory, found from the running binary.
pub fn tool_dir() -> PathBuf {
    env::current_exe()
        .ok()
        .and_then(|p| p.parent().map(|p| p.to_path_buf()))
        .unwrap_or_else(PathBuf::new)
}

/// The repository's work directory: the one named, else found by walking up
/// from the tool's own directory for a `firmware/` directory.
///
/// The tool lives in `<checkout>/tools/usse2/prof/`, several levels below the
/// work directory that holds `firmware/`.
pub fn find_root(named: Option<&Path>) -> Result<PathBuf, String> {
    if let Some(path) = named {
        return Ok(path.to_path_buf());
    }
    let mut dir = tool_dir();
    for _ in 0..10 {
        if dir.join("firmware").is_dir() {
            return Ok(dir);
        }
        if !dir.pop() {
            break;
        }
    }
    Err("cannot find the repository root; name one with --root".to_string())
}

/// The powervr_sgx checkout: `POWVR_SGX_DIR` when set, else found by walking
/// up from the tool's own directory for `tools/usse2/run.sh`, else the
/// default checkout under the work directory.
pub fn sgx_dir(root: &Path) -> PathBuf {
    if let Some(dir) = env::var_os("POWVR_SGX_DIR") {
        return PathBuf::from(dir);
    }
    let mut dir = tool_dir();
    for _ in 0..10 {
        if dir.join("tools/usse2/run.sh").is_file() {
            return dir;
        }
        if !dir.pop() {
            break;
        }
    }
    root.join("src/powervr_sgx")
}

/// The disassembler: the one named, else the debug build under usse2dis.
pub fn find_dis(args: &Args, root: &Path) -> Result<Dis, String> {
    let sgx = sgx_dir(root);
    let base = sgx.join("tools/usse2/usse2dis");
    let bin = match &args.dis {
        Some(path) => path.clone(),
        None => base.join("usse2dis/target/debug/usse2dis"),
    };
    if !bin.is_file() {
        return Err(format!(
            "the disassembler is not built ({}); build usse2dis or name one with --dis",
            bin.display()
        ));
    }
    let defs = match &args.defs {
        Some(path) => path.clone(),
        None => base.join("usse2.def"),
    };
    if !defs.is_file() {
        return Err(format!(
            "no usse2.def found ({}); name one with --defs",
            defs.display()
        ));
    }
    Ok(Dis { bin, defs })
}

/// The cost model: the one named, else the one beside the tool, else the
/// built-in default.
pub fn find_cost(named: Option<&Path>) -> Result<(Model, PathBuf), String> {
    if let Some(path) = named {
        return Ok((Model::load(path)?, path.to_path_buf()));
    }
    // usse2.cost sits in the crate directory, two levels up from the binary.
    let mut dir = tool_dir();
    for _ in 0..2 {
        dir.pop();
    }
    let beside = dir.join("usse2.cost");
    if beside.is_file() {
        return Ok((Model::load(&beside)?, beside));
    }
    Ok((Model::parse(Model::DEFAULT)?, PathBuf::from("(default)")))
}

/// The file's name without its extension, for a shader with no header.
fn stem(path: &Path) -> String {
    path.file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "shader".to_string())
}

/// Run the tool; the exit code says whether it could.
pub fn run(args: Args) -> Result<(), String> {
    let root = find_root(args.root.as_deref())?;
    let dis = find_dis(&args, &root)?;
    let (model, cost_path) = find_cost(args.cost.as_deref())?;
    let run_parent = args
        .lab
        .clone()
        .unwrap_or_else(|| root.join("firmware/work/usse2/lab/prof/run"));

    let input = args.input.clone().unwrap();
    let text = fs::read_to_string(&input)
        .map_err(|e| format!("cannot read {}: {e}", input.display()))?;
    let name = compile::shader_name(&text, &stem(&input));
    let text = compile::with_header(&text, args.stage, &name);
    let source = source::Source::parse(&text, args.stage, &name);

    // The first compiler is the one the run profiles with; --compare names
    // two, and the first of them is profiled and printed.
    let versions = if args.compare.is_empty() {
        vec![args.compiler.clone()]
    } else {
        args.compare.clone()
    };
    for version in &versions {
        if !compile::is_known(version) {
            return Err(format!("'{version}' is not a compiler (1.9, 1.17 or 1.14)"));
        }
    }

    let mut reports = Vec::new();
    for version in &versions {
        let compiler = Compiler::find(version)?;
        // The run's own directory: one per compiler, so a compare leaves both
        // sides' variants side by side.
        let dir = compile::run_dir(&run_parent, &compile::stamp()).join(version);
        let _ = fs::create_dir_all(&dir);
        let plan = Plan {
            compiler: &compiler,
            dis: &dis,
            root: &root,
            dir: &dir,
        };
        let report = profile::profile(&plan, &source, &text)?;
        reports.push(report);
    }

    let options = report::Options { words: args.words };
    let first = reports
        .first()
        .ok_or_else(|| "no compiler was profiled".to_string())?;
    print!("{}", report::render(first, &source, &model, &options));
    if let Some(second) = reports.get(1) {
        print!("{}", report::compare(first, second));
    }
    eprintln!("usse2prof: cost model {}", cost_path.display());
    Ok(())
}

/// The program's entry point, so both the binary and the tests can drive it.
pub fn run_main() -> ExitCode {
    let argv: Vec<String> = env::args().collect();
    let args = match parse_args(&argv) {
        Ok(args) => args,
        // --help prints its own text and is not an error.
        Err(message) if message.is_empty() => return ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("usse2prof: {message}");
            return ExitCode::FAILURE;
        }
    };
    match run(args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("usse2prof: {message}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn argv(items: &[&str]) -> Vec<String> {
        items.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn a_shader_file_is_the_positional_argument() {
        let args = parse_args(&argv(&["usse2prof", "demo.glsl"])).unwrap();
        assert_eq!(args.input.as_deref(), Some(Path::new("demo.glsl")));
        assert_eq!(args.stage, Stage::Frag);
        assert_eq!(args.compiler, "1.9");
    }

    #[test]
    fn the_stage_and_compiler_are_read() {
        let args = parse_args(&argv(&["usse2prof", "--stage", "vert", "--compiler", "1.17", "x"])).unwrap();
        assert_eq!(args.stage, Stage::Vert);
        assert_eq!(args.compiler, "1.17");
    }

    #[test]
    fn a_missing_shader_is_an_error() {
        assert!(parse_args(&argv(&["usse2prof"])).is_err());
    }

    #[test]
    fn an_unknown_option_is_an_error() {
        assert!(parse_args(&argv(&["usse2prof", "--nope", "x"])).is_err());
    }

    #[test]
    fn compare_takes_two_compilers() {
        let args = parse_args(&argv(&["usse2prof", "--compare", "1.9", "1.17", "x"])).unwrap();
        assert_eq!(args.compare, vec!["1.9".to_string(), "1.17".to_string()]);
    }

    #[test]
    fn a_bad_stage_is_an_error() {
        assert!(parse_args(&argv(&["usse2prof", "--stage", "geom", "x"])).is_err());
    }

    #[test]
    fn the_stem_drops_the_extension() {
        assert_eq!(stem(Path::new("/x/demo.glsl")), "demo");
    }
}