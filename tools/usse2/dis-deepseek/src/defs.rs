//! Parsing the instruction definitions (`usse2.def`).
//!
//! One instruction form is one line:
//!
//! ```text
//! MNEMONIC  fixed...  arg...
//! ```
//!
//! * fixed: `name=value` on bit ranges, e.g. `h27-31=0x1f h18=1`. The name is
//!   only for people; matching looks at the bits.
//! * arg: `argname:bits[:status]`, bits like `l0-6` or one or more runs
//!   concatenated with commas (`l28,l30`; the first run holds the field's low
//!   bits). An optional `!` after the name inverts a one-bit field (`x!`).
//!   Status is `c` confirmed, `p` probable, `g` guessed.
//!
//! `#` starts a comment. The first matching line wins, so more specific forms
//! must come first.

use crate::bits::{parse_pos_full, Range, Side, Word};
use std::fmt;

/// How well the page backs a definition or an argument.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Status {
    /// `c`: confirmed on the page (hardware, or the page's "confirmed").
    Confirmed,
    /// `p`: the page calls it probable, or it is an SGX545 field that fits
    /// USSE2 ("usse1-fit").
    Probable,
    /// `g`: guessed; the page says the meaning is unknown or a guess.
    Guessed,
}

impl Status {
    /// The suffix printed after a probable (`~`) or guessed (`?`) value.
    pub fn mark(self) -> &'static str {
        match self {
            Status::Confirmed => "",
            Status::Probable => "~",
            Status::Guessed => "?",
        }
    }

    /// The letter used in the definition file.
    pub fn letter(self) -> char {
        match self {
            Status::Confirmed => 'c',
            Status::Probable => 'p',
            Status::Guessed => 'g',
        }
    }

    fn parse(s: &str) -> Option<Status> {
        match s {
            "c" => Some(Status::Confirmed),
            "p" => Some(Status::Probable),
            "g" => Some(Status::Guessed),
            _ => None,
        }
    }
}

impl fmt::Display for Status {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.letter())
    }
}

/// One bit (or contiguous run) that must hold a given value for the form to match.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FixedBit {
    /// The bits covered.
    pub range: Range,
    /// The value those bits must equal (in the low bits of `range`).
    pub value: u64,
}

impl FixedBit {
    /// True when the word's bits equal the required value.
    pub fn matches(&self, w: &Word) -> bool {
        w.extract(self.range) == self.value
    }
}

/// One argument of a form: a name and the bits its value comes from.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ArgDef {
    /// The name printed before `=`.
    pub name: String,
    /// The runs the value is built from, low bits first.
    pub runs: Vec<Range>,
    /// How well the page backs this argument's meaning.
    pub status: Status,
    /// `x!`: print 1 - x (a one-bit field read as its inverse).
    pub invert: bool,
}

impl ArgDef {
    /// The width of the argument in bits.
    pub fn width(&self) -> u32 {
        self.runs.iter().map(|r| r.width()).sum()
    }

    /// Read the argument's value from a word (without the invert).
    pub fn extract(&self, w: &Word) -> u64 {
        let mut value = 0u64;
        let mut shift = 0;
        // The first run holds the field's low bits.
        for r in &self.runs {
            value |= w.extract(*r) << shift;
            shift += r.width();
        }
        value
    }

    /// Every bit of every run, as absolute positions, for coverage.
    pub fn bits(&self) -> impl Iterator<Item = (Side, u8)> + '_ {
        self.runs
            .iter()
            .flat_map(|r| (r.lo..=r.hi).map(move |n| (r.side, n)))
    }
}

/// One instruction form: a mnemonic, its fixed bits and its arguments.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Def {
    /// The mnemonic printed for a match.
    pub mnemonic: String,
    /// The bits that select this form.
    pub fixed: Vec<FixedBit>,
    /// The arguments, printed in this order.
    pub args: Vec<ArgDef>,
    /// The source line in the file (for error messages).
    pub line: usize,
}

impl Def {
    /// True when every fixed bit matches the word.
    pub fn matches(&self, w: &Word) -> bool {
        self.fixed.iter().all(|f| f.matches(w))
    }
}

/// A parse error, with the line number it came from.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseError {
    /// 1-based line number in the definitions file.
    pub line: usize,
    /// What went wrong.
    pub message: String,
}

impl fmt::Display for ParseError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "line {}: {}", self.line, self.message)
    }
}

/// Parse a whole definitions file.
pub fn parse(text: &str) -> Result<Vec<Def>, ParseError> {
    let mut defs = Vec::new();
    for (i, raw) in text.lines().enumerate() {
        let line = i + 1;
        let body = raw.split('#').next().unwrap_or("").trim();
        if body.is_empty() {
            continue;
        }
        defs.push(parse_line(body, line)?);
    }
    Ok(defs)
}

fn err(line: usize, message: impl Into<String>) -> ParseError {
    ParseError { line, message: message.into() }
}

fn parse_line(body: &str, line: usize) -> Result<Def, ParseError> {
    let mut tokens = body.split_whitespace();
    let mnemonic = tokens.next().ok_or_else(|| err(line, "empty line"))?;
    let mut fixed = Vec::new();
    let mut args = Vec::new();
    for tok in tokens {
        if tok.contains('=') {
            // One token may pin several runs (`h2,h18=1`): one constraint per run.
            fixed.extend(parse_fixed(tok, line)?);
        } else {
            args.push(parse_arg(tok, line)?);
        }
    }
    if fixed.is_empty() {
        // A form with no fixed bit would match every word.
        return Err(err(line, format!("{mnemonic}: no fixed bits")));
    }
    Ok(Def { mnemonic: mnemonic.to_string(), fixed, args, line })
}

fn parse_fixed(tok: &str, line: usize) -> Result<Vec<FixedBit>, ParseError> {
    // One item is one range and one value, `h27-31=0x1f`. A token may hold
    // several items, separated by commas (`h2=1,h18=1`).
    let mut out = Vec::new();
    for item in tok.split(',') {
        let (bits, value) = item
            .split_once('=')
            .ok_or_else(|| err(line, format!("{item}: expected bits=value")))?;
        let mut rs = crate::bits::parse_range_list(bits)
            .ok_or_else(|| err(line, format!("{item}: bad bit range '{bits}'")))?;
        let value = parse_number(value).ok_or_else(|| err(line, format!("{item}: bad value")))?;
        // One item is one contiguous run.
        let range = rs.remove(0);
        if range.width() < 64 && value >> range.width() != 0 {
            return Err(err(
                line,
                format!("{item}: value {value:#x} does not fit {} bits", range.width()),
            ));
        }
        out.push(FixedBit { range, value });
    }
    Ok(out)
}

fn parse_arg(tok: &str, line: usize) -> Result<ArgDef, ParseError> {
    let parts: Vec<&str> = tok.split(':').collect();
    // Three parts (name:bits:status) or two (name:bits, status understood).
    if parts.len() != 3 && parts.len() != 2 {
        return Err(err(line, format!("{tok}: expected name:bits:status")));
    }
    let (name, invert) = match parts[0].strip_suffix('!') {
        // `name!` reads a one-bit field inverted.
        Some(n) => (n, true),
        None => (parts[0], false),
    };
    // Parse the bit list before the status colon is taken as part of the name.
    let runs = crate::bits::parse_range_list(parts[1])
        .ok_or_else(|| err(line, format!("{tok}: bad bit range '{}'", parts[1])))?;
    let status = match parts.get(2) {
        Some(s) => Status::parse(s)
            .ok_or_else(|| err(line, format!("{tok}: status must be c, p or g")))?,
        None => Status::Probable,
    };
    if invert && (runs.len() != 1 || runs[0].width() != 1) {
        return Err(err(line, format!("{tok}: '!' needs a one-bit field")));
    }
    if name.is_empty() {
        return Err(err(line, format!("{tok}: empty argument name")));
    }
    Ok(ArgDef { name: name.to_string(), runs, status, invert })
}

/// Numbers are decimal, or hex with a `0x` prefix.
fn parse_number(s: &str) -> Option<u64> {
    parse_pos_full(s)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_a_simple_form() {
        let defs = parse(
            "# comment\n\
             nop    h27-31=0x1f h20=0 end:h18:c\n",
        )
        .unwrap();
        assert_eq!(defs.len(), 1);
        let d = &defs[0];
        assert_eq!(d.mnemonic, "nop");
        assert_eq!(d.fixed.len(), 2);
        assert_eq!(d.args.len(), 1);
        assert_eq!(d.args[0].name, "end");
        assert_eq!(d.args[0].status, Status::Confirmed);
    }

    #[test]
    fn concatenated_runs_keep_order() {
        let d = &parse("x h27-31=0 p:l28,l30:p\n").unwrap()[0];
        assert_eq!(d.args[0].runs.len(), 2);
        assert_eq!(d.args[0].width(), 2);
        // l28 is the field's bit 0, l30 its bit 1 (the page: "l30 is bit 1").
        let mut w = Word::new(0, 0);
        w.set(d.args[0].runs[1], 1);
        assert_eq!(d.args[0].extract(&w), 2);
    }

    #[test]
    fn inverted_one_bit_field() {
        let d = &parse("add h27-31=1 n:h12:p\n").unwrap()[0];
        let i = &parse("add h27-31=1 n!:h12:g\n").unwrap()[0];
        assert!(i.args[0].invert);
        assert!(!d.args[0].invert);
        assert_eq!(i.args[0].name, "n");
        // Inversion needs a one-bit field.
        assert!(parse("x h27-31=1 z!:l0-1:p\n").is_err());
    }

    #[test]
    fn rejects_bad_lines() {
        assert!(parse("x\n").is_err()); // no fixed bits
        assert!(parse("x h27-31=0x40\n").is_err()); // value too wide
        assert!(parse("x h27-31=0 a:l0:q\n").is_err()); // bad status
        assert!(parse("x h27-99=0\n").is_err()); // bad position
    }

    #[test]
    fn errors_carry_line_numbers() {
        let e = parse("nop h27-31=0x1f\n\n# c\nbad h27-31=zz\n").unwrap_err();
        assert_eq!(e.line, 4);
    }

    #[test]
    fn decimal_and_hex_values() {
        // Three items, each one run and one value.
        let d = &parse("x h4-8=31 h1=0 h2=1\n").unwrap()[0];
        assert_eq!(d.fixed.len(), 3);
        assert_eq!(d.fixed[0].value, 31);
        assert_eq!(d.fixed[1].value, 0);
        assert_eq!(d.fixed[2].value, 1);
    }

    #[test]
    fn fixed_on_several_runs() {
        // A token with two `bits=value` items pins both bits.
        let d = &parse("x h27-31=1 h2=1,h3=1\n").unwrap()[0];
        assert_eq!(d.fixed.len(), 3);
        assert_eq!((d.fixed[1].range, d.fixed[1].value), (Range::new(Side::High, 2, 2).unwrap(), 1));
        assert_eq!((d.fixed[2].range, d.fixed[2].value), (Range::new(Side::High, 3, 3).unwrap(), 1));
        let mut w = Word::new(0, 0);
        w.set(d.fixed[0].range, 1);
        w.set(d.fixed[1].range, 1);
        assert!(!d.matches(&w)); // h3 still 0
        w.set(d.fixed[2].range, 1);
        assert!(d.matches(&w));
    }

    #[test]
    fn status_marks() {
        assert_eq!(Status::Confirmed.mark(), "");
        assert_eq!(Status::Probable.mark(), "~");
        assert_eq!(Status::Guessed.mark(), "?");
    }

    #[test]
    fn side_is_reachable() {
        assert_eq!(Side::High.letter(), 'h');
    }
}
