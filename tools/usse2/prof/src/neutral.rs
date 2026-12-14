//! Neutralising one line of a shader so the rest of it still compiles.
//!
//! Deleting a declaration line is not enough: the lines that read the value
//! stop compiling and the variant says nothing. The other way to take a line
//! out is to leave its shape and empty its meaning -- declare the variable
//! but never give it a value, or give a statement a constant the following
//! lines still accept -- so the shader stays valid and the words that the
//! line's own work produced are the ones that disappear.
//!
//! The forms this module knows are the shapes GLSL ES 1.00 shaders use. A
//! line it cannot read is left alone and reported, so the profiler says which
//! of its candidates it could not change rather than guessing.

/// One line, rewritten so the shader still compiles without it.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Neutral {
    /// The line's text with the work taken out.
    pub text: String,
    /// What the rewrite did, for the report.
    pub how: String,
}

/// The GLSL ES 1.00 types a shader may declare, longest first so that `ivec4`
/// is not read as `ivec`.
pub const TYPES: [&str; 12] = [
    "mat4", "mat3", "ivec4", "ivec3", "ivec2", "vec4", "vec3", "vec2", "float", "int", "bool",
    "sampler2D",
];

/// Rewrite one line so the shader still compiles without this line's work.
///
/// Returns `None` when the line is not one of the known shapes; the caller
/// then deletes it and lets the compile decide.
pub fn neutralise(text: &str) -> Option<Neutral> {
    let trimmed = text.trim();
    let body = trimmed.strip_suffix(';')?;
    // A declaration with a value: 'vec4 a = v * 2.0'. Keep the declaration,
    // take the value: an uninitialised local is legal GLSL and the compiler
    // drops whatever no output reads, so the lines that read `a` still
    // compile and the words the value produced are the ones that disappear.
    if let Some(decl) = declaration_with_value(body) {
        return Some(Neutral {
            text: format!("{decl};"),
            how: "the value was taken out of the declaration".to_string(),
        });
    }
    // A plain declaration already: 'vec4 a'. There is no value to take, so
    // the line is left as it stands.
    if let Some(decl) = plain_declaration(body) {
        return Some(Neutral {
            text: format!("{decl};"),
            how: "the declaration was left and nothing added".to_string(),
        });
    }
    // An assignment to a local: 'a = v * 2.0'. The name stays so the lines
    // that read it still compile; the value becomes a constant of the same
    // shape.
    if let Some(target) = assignment(body) {
        return Some(Neutral {
            text: format!("{target} = {PAD};"),
            how: "the value became a constant".to_string(),
        });
    }
    None
}

/// The constant a neutralised assignment gets.
///
/// One value fits every type the corpus uses, so the rewrite does not need to
/// know the target's type: `0.0` converts to float, vec2, vec3, vec4 and mat
/// alike, and to int when the target is an integer.
const PAD: &str = "0.0";

/// Split `TYPE name = value` and return the declaration `TYPE name`, the part
/// that stays when the value is taken out.
fn declaration_with_value(body: &str) -> Option<String> {
    let (head, _value) = body.split_once('=')?;
    let name = head.trim();
    if !is_declaration_of(name) {
        return None;
    }
    Some(name.to_string())
}

/// The declaration of a line that declares without a value: `TYPE name`.
fn plain_declaration(body: &str) -> Option<String> {
    let mut words = body.split_whitespace();
    let ty = words.next()?;
    if !TYPES.contains(&ty) {
        return None;
    }
    let name = words.next()?;
    // Nothing but the name may follow: 'vec4 a' and not 'vec4 a b'.
    if words.next().is_some() {
        return None;
    }
    Some(format!("{ty} {name}"))
}

/// The target of an assignment: the words before the '='.
///
/// The target must be a single plain name -- a swizzle (`a.xy`), an index
/// (`a[0]`) or a call would need the compiler's own types to rewrite around,
/// and this module does not know them, so those are left alone.
fn assignment(body: &str) -> Option<String> {
    let (target, _) = body.split_once('=')?;
    let target = target.trim();
    if !is_simple_name(target) {
        return None;
    }
    Some(target.to_string())
}

/// Whether one word is a plain GLSL name: a letter or underscore first, then
/// letters, digits or underscores. A swizzle, an index or a space makes it
/// something else.
fn is_simple_name(s: &str) -> bool {
    let mut chars = s.chars();
    match chars.next() {
        Some(c) if c.is_alphabetic() || c == '_' => {}
        _ => return false,
    }
    chars.all(|c| c.is_alphanumeric() || c == '_')
}

/// Whether one line declares a value of one of GLSL's types.
fn is_declaration_of(head: &str) -> bool {
    let mut words = head.split_whitespace();
    match words.next() {
        Some(ty) => TYPES.contains(&ty) && words.count() == 1,
        None => false,
    }
}

/// The value a neutralised line gives, for the report's note.
#[cfg(test)]
pub const PAD_VALUE: &str = PAD;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_declaration_with_a_value_loses_its_value() {
        let n = neutralise("    vec4 a = v * 2.0;").unwrap();
        assert_eq!(n.text, "vec4 a;");
    }

    #[test]
    fn a_declaration_without_a_value_is_left() {
        let n = neutralise("    vec4 a;").unwrap();
        assert_eq!(n.text, "vec4 a;");
    }

    #[test]
    fn an_assignment_loses_its_value() {
        let n = neutralise("    a = v * 2.0;").unwrap();
        assert_eq!(n.text, format!("a = {PAD};"));
    }

    #[test]
    fn a_swizzle_target_is_not_rewritten() {
        // 'a.xy = ...' needs the compiler's own types; leave it alone.
        assert!(neutralise("    a.xy = v;").is_none());
    }

    #[test]
    fn an_output_line_loses_its_value() {
        // 'gl_FragColor = b;' is an assignment to a single name, so the
        // neutraliser turns its value into the constant 0.0.
        assert!(neutralise("    gl_FragColor = b;").is_some());
    }

    #[test]
    fn a_line_with_no_semicolon_is_left_alone() {
        assert!(neutralise("    vec4 a = v * 2.0").is_none());
    }

    #[test]
    fn a_mat_declaration_is_found() {
        let n = neutralise("mat4 m = mat4(1.0);").unwrap();
        assert_eq!(n.text, "mat4 m;");
    }

    #[test]
    fn a_bare_call_is_left_alone() {
        assert!(neutralise("    foo(a, b);").is_none());
    }
}