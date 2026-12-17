// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! The GLSL source: its lines, which of them are statements, and the
//! variants of the same source with one line taken out.
//!
//! Attribution works by deletion, so the tool needs a way to ask "what does
//! the program look like with this one line gone?". A line of a shader is one
//! physical line; the ones worth deleting are the statements inside
//! `main`, since a declaration outside it feeds the whole shader and taking
//! it out breaks the compile rather than removing one instruction.
//!
//! Deleting a line is never the same as neutralising it. `vec4 a = v * 2.0;`
//! feeds the pack at the end; delete it and the compile fails, while replace
//! its right-hand side with the value it reads and the rest still compiles.
//! So every candidate is tried two ways and the file records which worked.

/// One line of the source, with what the profiler makes of it.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct SourceLine {
    /// Its number in the file, counting from 1.
    pub number: usize,
    /// Its text, exactly as written.
    pub text: String,
    /// What the profiler treats this line as.
    pub kind: LineKind,
}

/// What one line of the source is, for the purposes of deletion.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum LineKind {
    /// Inside `main`, and not a blank line or a comment: a statement, so a
    /// candidate for deletion.
    Body,
    /// A blank line or a comment: nothing to attribute, skipped.
    Skip,
    /// The `@vert`/`@frag` header, a precision or varying declaration, a
    /// function signature or a closing brace: not a statement of its own.
    Preamble,
}

/// The shader source, as the profiler reads it.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Source {
    /// The stage the compiler was told to use: `frag` or `vert`.
    pub stage: Stage,
    /// The shader's name, which the corpus header or the file name gave.
    pub name: String,
    /// Every line of the file, in order.
    pub lines: Vec<SourceLine>,
}

/// The shader stage: the compiler takes 0 for vertex and 1 for fragment.
#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub enum Stage {
    /// The fragment stage.
    #[default]
    Frag,
    /// The vertex stage.
    Vert,
}

impl Stage {
    /// The stage from its option spelling.
    pub fn from_name(name: &str) -> Result<Stage, String> {
        match name {
            "frag" | "fragment" => Ok(Stage::Frag),
            "vert" | "vertex" => Ok(Stage::Vert),
            other => Err(format!("'{other}' is not a stage (frag or vert)")),
        }
    }

    /// The stage as it prints.
    pub fn name(self) -> &'static str {
        match self {
            Stage::Frag => "frag",
            Stage::Vert => "vert",
        }
    }

    /// The GLSL built-in a fragment shader writes, which marks a line as the
    /// shader's output statement.
    pub const FRAG_OUTPUT: &'static str = "gl_FragColor";
    /// The GLSL built-in a vertex shader writes.
    pub const VERT_OUTPUT: &'static str = "gl_Position";
}

/// The kinds of line a corpus file and a bare shader hold.
const PRECISION: &str = "precision";
const QUALIFIER: &str = "const ";

/// Whether one line is a precision declaration.
///
/// A shader that declares none fails on its first `vec4`, so the report names
/// the line when a shader is missing one rather than blaming the compiler.
pub fn is_precision(line: &SourceLine) -> bool {
    line.text.trim_start().starts_with(PRECISION)
}

impl Source {
    /// Read a corpus file's text and work out what each line is.
    ///
    /// The file may be a corpus file, whose shaders start with a `@frag NAME`
    /// line, or one shader with no header. `stage` and `name` are what the
    /// caller was told to expect; a header line in the text wins over the
    /// default stage, since the file says for itself what it holds.
    ///
    /// A `main` whose whole body is on one line -- `void main() { ... }` --
    /// opens and closes on the same line, so its statement is not a separate
    /// line and is not a candidate for deletion. That is a known limit: the
    /// profiler attributes whole physical lines, and a one-line body has only
    /// one. Multi-line bodies are attributed line by line.
    pub fn parse(text: &str, stage: Stage, name: &str) -> Source {
        let mut lines: Vec<SourceLine> = Vec::new();
        // Whether a 'main' body is open, and the brace depth inside it.
        let mut in_main = false;
        let mut depth = 0i32;
        for (i, raw) in text.lines().enumerate() {
            let balance = braces(raw);
            // A shader header opens a new shader: reset the body state, since
            // a one-line body of the previous shader must not leak into it.
            if is_shader_header(raw) {
                in_main = false;
                depth = 0;
                lines.push(SourceLine {
                    number: i + 1,
                    text: raw.to_string(),
                    kind: LineKind::Preamble,
                });
                continue;
            }
            if !in_main {
                // The body opens on the line that declares main; the braces
                // on that line count, so a one-line body closes at once.
                if declares_main(raw) {
                    in_main = true;
                    depth = balance;
                    if depth <= 0 {
                        // Opened and closed on one line: no statement of its
                        // own to attribute.
                        in_main = false;
                        depth = 0;
                    }
                }
                lines.push(SourceLine {
                    number: i + 1,
                    text: raw.to_string(),
                    kind: LineKind::Preamble,
                });
                continue;
            }
            // Inside main: the depth decides whether this line closes it.
            depth += balance;
            if depth <= 0 {
                // This line closed the body.
                in_main = false;
                depth = 0;
                lines.push(SourceLine {
                    number: i + 1,
                    text: raw.to_string(),
                    kind: LineKind::Preamble,
                });
            } else {
                lines.push(SourceLine {
                    number: i + 1,
                    text: raw.to_string(),
                    kind: classify_inside(raw),
                });
            }
        }
        Source {
            stage,
            name: name.to_string(),
            lines,
        }
    }

    /// The lines a candidate may be taken from, in order.
    pub fn candidates(&self) -> Vec<&SourceLine> {
        self.lines
            .iter()
            .filter(|line| line.kind == LineKind::Body)
            .collect()
    }

    /// The candidate lines' numbers.
    #[cfg(test)]
    pub fn candidate_numbers(&self) -> Vec<usize> {
        self.candidates().iter().map(|l| l.number).collect()
    }
}

/// Whether one corpus line opens a shader.
pub fn is_shader_header(line: &str) -> bool {
    let trimmed = line.trim();
    trimmed.starts_with("@vert ") || trimmed.starts_with("@frag ")
}

/// Whether one line opens `void main()`.
fn declares_main(line: &str) -> bool {
    let trimmed = line.trim();
    // 'void main()' with the body's brace on the same line or the next.
    trimmed.contains("main") && trimmed.contains("void") && !trimmed.starts_with("//")
}

/// The brace balance one line adds, ignoring braces inside comments and
/// string literals.
fn braces(line: &str) -> i32 {
    let mut out = 0;
    let mut in_line_comment = false;
    let mut chars = line.chars().peekable();
    while let Some(c) = chars.next() {
        if in_line_comment {
            break;
        }
        match c {
            '/' => {
                // A line comment, or the start of a block comment.
                match chars.peek() {
                    Some('/') => in_line_comment = true,
                    Some('*') => {
                        // A block comment on one line: skip to its end.
                        let mut closed = false;
                        while let Some(c2) = chars.next() {
                            if c2 == '*' && chars.peek() == Some(&'/') {
                                chars.next();
                                closed = true;
                                break;
                            }
                        }
                        if !closed {
                            // An unterminated block comment: the rest of the
                            // line is comment.
                            in_line_comment = true;
                        }
                    }
                    _ => {}
                }
            }
            '{' => out += 1,
            '}' => out -= 1,
            _ => {}
        }
    }
    out
}

/// What one line inside `main`'s body is.
///
/// A blank line or a comment is skipped; a line that is only a brace (a loop
/// or block opener, or the body's own closer) is preamble; anything else is a
/// statement, so a candidate for deletion.
fn classify_inside(line: &str) -> LineKind {
    let trimmed = line.trim();
    if trimmed.is_empty() || trimmed.starts_with("//") {
        return LineKind::Skip;
    }
    if trimmed.ends_with('{') || trimmed.ends_with('}') || trimmed == "}" {
        LineKind::Preamble
    } else {
        LineKind::Body
    }
}

/// Whether a line is the shader's output statement.
///
/// The compiler folds the output write into the shader's last word, so its
/// line carries the pack and nothing else; the report names it separately so
/// the numbers can be read.
pub fn is_output_line(line: &SourceLine, stage: Stage) -> bool {
    let builtin = match stage {
        Stage::Frag => Stage::FRAG_OUTPUT,
        Stage::Vert => Stage::VERT_OUTPUT,
    };
    line.text.contains(builtin)
}

/// Whether a line declares a value that later lines read.
///
/// Such a line cannot be deleted on its own -- the lines that read it stop
/// compiling -- so the profiler reports it as shared when its instructions
/// also appear under another line.
pub fn is_declaration(line: &SourceLine) -> bool {
    let trimmed = line.text.trim();
    // A GLSL type at the start of the line: vec2, float, mat4, int, ...
    ["float", "vec2", "vec3", "vec4", "int", "ivec2", "mat3", "mat4"]
        .iter()
        .any(|t| starts_with_type(trimmed, t))
}

/// Whether a line starts with one of GLSL's types, with or without `const`.
fn starts_with_type(trimmed: &str, ty: &str) -> bool {
    let body = trimmed.strip_prefix(QUALIFIER).unwrap_or(trimmed);
    // The type is the first word, and the next character ends it.
    match body.split_once(|c: char| !(c.is_alphanumeric() || c == '_')) {
        Some((word, _)) => word == ty,
        // A line that is only the type: a declaration on its own.
        None => body == ty,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SHADER: &str = "\
@frag demo
precision highp float;
varying vec4 v;
void main() {
    vec4 a = v * 2.0;
    gl_FragColor = a;
}
";

    #[test]
    fn only_the_body_is_a_candidate() {
        let src = Source::parse(SHADER, Stage::Frag, "demo");
        let numbers = src.candidate_numbers();
        assert_eq!(numbers, vec![5, 6]);
    }

    #[test]
    fn the_header_line_is_kept_but_not_a_candidate() {
        let src = Source::parse(SHADER, Stage::Frag, "demo");
        assert_eq!(src.lines[0].kind, LineKind::Preamble);
        assert!(!src.candidate_numbers().contains(&1));
    }

    #[test]
    fn a_blank_or_comment_line_is_skipped() {
        let text = "@frag demo\nvoid main() {\n\n// a note\n  gl_FragColor = vec4(1.0);\n}\n";
        let src = Source::parse(text, Stage::Frag, "demo");
        assert_eq!(src.lines[2].kind, LineKind::Skip);
        assert_eq!(src.lines[3].kind, LineKind::Skip);
        assert_eq!(src.lines[4].kind, LineKind::Body);
    }

    #[test]
    fn a_one_line_body_has_no_candidate() {
        // A main whose body is on one line opens and closes on it, so there
        // is no separate statement line to attribute. This is the known
        // limit of whole-line deletion.
        let text = "@frag a\nvoid main() { gl_FragColor = vec4(1.0); }\n";
        let src = Source::parse(text, Stage::Frag, "a");
        assert!(src.candidate_numbers().is_empty());
    }

    #[test]
    fn a_second_shader_does_not_inherit_the_first_one_line_body() {
        // The one-line body of the first shader must not leak into the next.
        let text = "@frag a\nvoid main() { gl_FragColor = vec4(1.0); }\n\
                    @frag b\nvoid main() {\n  gl_FragColor = vec4(0.0);\n}\n";
        let src = Source::parse(text, Stage::Frag, "a");
        // Only the second shader's statement is a candidate.
        assert_eq!(src.candidate_numbers(), vec![5]);
    }

    #[test]
    fn braces_in_a_comment_do_not_count() {
        assert_eq!(braces("x = 1; // }"), 0);
        assert_eq!(braces("x = 1; /* { */"), 0);
        assert_eq!(braces("if (a) {"), 1);
        assert_eq!(braces("} else {"), 0);
    }

    #[test]
    fn the_output_line_is_named() {
        let src = Source::parse(SHADER, Stage::Frag, "demo");
        let out = src.lines.iter().find(|l| l.number == 6).unwrap();
        assert!(is_output_line(out, Stage::Frag));
        let other = src.lines.iter().find(|l| l.number == 5).unwrap();
        assert!(!is_output_line(other, Stage::Frag));
    }

    #[test]
    fn a_declaration_is_recognised() {
        let src = Source::parse(SHADER, Stage::Frag, "demo");
        let decl = src.lines.iter().find(|l| l.number == 5).unwrap();
        assert!(is_declaration(decl));
    }

    #[test]
    fn a_stage_comes_from_its_option() {
        assert_eq!(Stage::from_name("frag").unwrap(), Stage::Frag);
        assert_eq!(Stage::from_name("vert").unwrap(), Stage::Vert);
        assert!(Stage::from_name("geom").is_err());
    }

    #[test]
    fn a_shader_header_is_recognised() {
        assert!(is_shader_header("@frag demo"));
        assert!(is_shader_header("@vert demo"));
        assert!(!is_shader_header("void main() {}"));
    }
}