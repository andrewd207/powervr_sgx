// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! Neutralising one line of a shader so the rest of it still compiles.
//!
//! Deleting a declaration line is not enough: the lines that read the value
//! stop compiling and the variant says nothing. The way the profiler takes a
//! line out is to **substitute** its right-hand side with a fresh uniform of
//! the same type -- `vec4 t = a * u;` becomes `vec4 t = _p0;`, with
//! `uniform vec4 _p0;` declared at global scope -- so the variable still
//! exists and the lines that read it still compile, but the work that produced
//! its value is gone. Those words are the ones that disappear.
//!
//! Substitution is preferred over leaving the declaration uninitialised: an
//! uninitialised local has no defined value, and the compiler may then drop or
//! reshape whatever reads it, which muddies the diff. A fresh uniform is a
//! well-defined input the compiler must read, so only the line's own work is
//! removed.
//!
//! The forms this module knows are the shapes GLSL ES 1.00 shaders use. A
//! line it cannot read is left alone and reported, so the profiler says which
//! of its candidates it could not change rather than guessing.

/// One line, rewritten so the shader still compiles without it.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Neutral {
    /// The line's replacement text: `TYPE name = _pN;` or `name = _pN;`.
    pub text: String,
    /// The global uniform declaration to insert, e.g. `uniform vec4 _p0;`.
    /// Empty when the replacement needs no new declaration.
    pub decl: String,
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
/// `index` is a number unique to this line within the run, used to name the
/// fresh uniform `_p<index>` so two neutralised lines do not collide.
///
/// Returns `None` when the line is not one of the known shapes; the caller
/// then leaves it alone.
pub fn neutralise(text: &str, index: usize) -> Option<Neutral> {
    let trimmed = text.trim();
    let body = trimmed.strip_suffix(';')?;
    // A declaration with a value: 'vec4 a = v * 2.0'. The type is on the line,
    // so substitute a fresh uniform of that type and keep the declaration.
    if let Some((ty, name)) = declaration_with_value(body) {
        return Some(Neutral {
            text: format!("{ty} {name} = _p{index};"),
            decl: format!("uniform {ty} _p{index};"),
            how: format!("the value was replaced by the uniform _p{index}"),
        });
    }
    // A plain declaration already: 'vec4 a'. There is no value to take, so
    // the line is left as it stands and needs no uniform.
    if let Some(decl) = plain_declaration(body) {
        return Some(Neutral {
            text: format!("{decl};"),
            decl: String::new(),
            how: "the declaration was left and nothing added".to_string(),
        });
    }
    // An assignment to a name ('a = v * 2.0') is handled by
    // `neutralise_assignment`, which needs the target's type from the
    // shader's declarations; this line-alone pass cannot know it, so it
    // leaves the line alone.
    None
}

/// Rewrite an assignment `target = RHS;` to `target = _p<index>;`, declaring
/// `uniform TYPE _p<index>;` where TYPE is looked up in the shader's declared
/// types.
///
/// This is the assignment form the line-alone `neutralise` cannot do, because
/// the type of `target` is not on the line. `types` maps a declared name to its
/// type; a target that is not in the map (and so has no known type) returns
/// `None`.
pub fn neutralise_assignment(text: &str, index: usize, types: &NameTypes) -> Option<Neutral> {
    let trimmed = text.trim();
    let body = trimmed.strip_suffix(';')?;
    let target = assignment(body)?;
    let ty = types.get(&target)?;
    Some(Neutral {
        text: format!("{target} = _p{index};"),
        decl: format!("uniform {ty} _p{index};"),
        how: format!("the value was replaced by the uniform _p{index}"),
    })
}

/// Neutralise the shader's output line, whose target is a built-in.
///
/// The output is written by `gl_FragColor` (fragment) or `gl_Position`
/// (vertex), both always `vec4`, so the fresh uniform is declared `vec4`
/// without needing a type map. This is the output line's own substitution:
/// it is used only when the line's right-hand side is a computation the
/// profiler should attribute, not a bare reference (see
/// `output_rhs_is_bare` in the caller).
pub fn neutralise_output(text: &str, index: usize) -> Option<Neutral> {
    let trimmed = text.trim();
    let body = trimmed.strip_suffix(';')?;
    let (target, _rhs) = body.split_once('=')?;
    let target = target.trim();
    if !is_simple_name(target) {
        return None;
    }
    Some(Neutral {
        text: format!("{target} = _p{index};"),
        decl: format!("uniform vec4 _p{index};"),
        how: format!("the value was replaced by the uniform _p{index}"),
    })
}

/// The declared types of a shader's locals, keyed by name.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct NameTypes {
    map: std::collections::BTreeMap<String, String>,
}

impl NameTypes {
    /// Read the types from a shader's source lines: every `TYPE name` and
    /// `TYPE name = ...` declaration of a local. Only the head before the
    /// `=` is looked at, so `vec4 t = a * u;` yields `t -> vec4`.
    pub fn from_source(lines: &[String]) -> NameTypes {
        let mut map = std::collections::BTreeMap::new();
        for line in lines {
            let trimmed = line.trim();
            let body = trimmed.strip_suffix(';').unwrap_or(trimmed);
            // The part before '=' is the declaration head 'TYPE name'.
            let head = body.split('=').next().unwrap_or(body).trim();
            if let Some((ty, name)) = declaration_head(head) {
                map.insert(name.to_string(), ty.to_string());
            }
        }
        NameTypes { map }
    }

    /// The type of one declared name, if it was declared.
    pub fn get(&self, name: &str) -> Option<&str> {
        self.map.get(name).map(|s| s.as_str())
    }
}

/// Split the head of a declaration, `TYPE name`, into the type and the
/// variable name. The head must be exactly a type followed by one name, so
/// `vec4 a` matches and `vec4 a b` or `a.xy` does not.
fn declaration_head(body: &str) -> Option<(&str, &str)> {
    let mut words = body.split_whitespace();
    let ty = words.next()?;
    if !TYPES.contains(&ty) {
        return None;
    }
    let name = words.next()?;
    // Nothing but the type and the name may follow.
    if words.next().is_some() {
        return None;
    }
    Some((ty, name))
}

/// Split `TYPE name = value` and return the type and the declared name.
fn declaration_with_value(body: &str) -> Option<(String, String)> {
    let (head, _value) = body.split_once('=')?;
    let (ty, name) = declaration_head(head.trim())?;
    Some((ty.to_string(), name.to_string()))
}

/// The declaration of a line that declares without a value: `TYPE name`.
fn plain_declaration(body: &str) -> Option<String> {
    let (ty, name) = declaration_head(body)?;
    Some(format!("{ty} {name}"))
}

/// The target of an assignment: the word before the '='.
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_declaration_with_a_value_becomes_a_uniform() {
        let n = neutralise("    vec4 a = v * 2.0;", 0).unwrap();
        assert_eq!(n.text, "vec4 a = _p0;");
        assert_eq!(n.decl, "uniform vec4 _p0;");
    }

    #[test]
    fn a_declaration_without_a_value_is_left() {
        let n = neutralise("    vec4 a;", 0).unwrap();
        assert_eq!(n.text, "vec4 a;");
        assert!(n.decl.is_empty());
    }

    #[test]
    fn the_uniform_index_is_used_in_the_name() {
        let n = neutralise("    float d = dot(t, a);", 3).unwrap();
        assert_eq!(n.text, "float d = _p3;");
        assert_eq!(n.decl, "uniform float _p3;");
    }

    #[test]
    fn a_mat_declaration_is_found() {
        let n = neutralise("mat4 m = mat4(1.0);", 0).unwrap();
        assert_eq!(n.text, "mat4 m = _p0;");
        assert_eq!(n.decl, "uniform mat4 _p0;");
    }

    #[test]
    fn an_assignment_is_not_rewritten_by_the_line_alone() {
        // An assignment needs the target's type, which the line alone does
        // not carry, so `neutralise` leaves it to `neutralise_assignment`.
        assert!(neutralise("    a = v * 2.0;", 0).is_none());
    }

    #[test]
    fn a_swizzle_target_is_not_rewritten() {
        // 'a.xy = ...' needs the compiler's own types; leave it alone.
        assert!(neutralise("    a.xy = v;", 0).is_none());
    }

    #[test]
    fn a_line_with_no_semicolon_is_left_alone() {
        assert!(neutralise("    vec4 a = v * 2.0", 0).is_none());
    }

    #[test]
    fn a_bare_call_is_left_alone() {
        assert!(neutralise("    foo(a, b);", 0).is_none());
    }

    #[test]
    fn an_assignment_with_a_known_type_becomes_a_uniform() {
        // Build a map by hand: 'a' is a vec4.
        let lines = vec!["vec4 a;".to_string()];
        let types = NameTypes::from_source(&lines);
        assert_eq!(types.get("a"), Some("vec4"));
        let n = neutralise_assignment("    a = v * 2.0;", 1, &types).unwrap();
        assert_eq!(n.text, "a = _p1;");
        assert_eq!(n.decl, "uniform vec4 _p1;");
    }

    #[test]
    fn an_assignment_with_an_unknown_type_is_left() {
        let lines: Vec<String> = vec![];
        let types = NameTypes::from_source(&lines);
        // 'a' was never declared, so its type is unknown.
        assert!(neutralise_assignment("    a = v * 2.0;", 0, &types).is_none());
    }

    #[test]
    fn the_output_line_becomes_a_vec4_uniform() {
        // gl_FragColor and gl_Position are always vec4, so the uniform needs
        // no type map.
        let n = neutralise_output("    gl_FragColor = v * 2.0;", 2).unwrap();
        assert_eq!(n.text, "gl_FragColor = _p2;");
        assert_eq!(n.decl, "uniform vec4 _p2;");
        let n = neutralise_output("    gl_Position = p;", 0).unwrap();
        assert_eq!(n.text, "gl_Position = _p0;");
        assert_eq!(n.decl, "uniform vec4 _p0;");
    }

    #[test]
    fn a_swizzle_output_target_is_not_rewritten() {
        assert!(neutralise_output("    gl_FragColor.xy = v;", 0).is_none());
    }

    #[test]
    fn the_type_map_reads_declarations_with_values() {
        let lines = vec![
            "vec4 t = a * u;".to_string(),
            "float d = dot(t, a);".to_string(),
            "vec4 r = fract(t);".to_string(),
        ];
        let types = NameTypes::from_source(&lines);
        assert_eq!(types.get("t"), Some("vec4"));
        assert_eq!(types.get("d"), Some("float"));
        assert_eq!(types.get("r"), Some("vec4"));
    }
}