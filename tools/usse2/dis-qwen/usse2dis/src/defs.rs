//! The definitions file: one line per USSE2 instruction form.
//!
//! A line is
//!
//! ```text
//! MNEMONIC  fixed-bit pattern  argname:bits[:status] ...
//! ```
//!
//! The fixed pattern picks the form out of the class: `name=value` on bit
//! ranges, `h27-31=0x1f h18=1`, or `-` when nothing is fixed. Each argument
//! names the bits it reads, `l0-6` or `h3`, and may concatenate several
//! ranges, `l28,l30`. The status says how well the page settles the field:
//! `c` confirmed, `p` probable, `g` guessed; omitted, it is taken as guessed.
//!
//! Lines are tried in file order, so a narrow form must come before a broad
//! one that would also match it. Comments start with `#`; blank lines are
//! skipped.

use std::fs;
use std::path::Path;

use crate::bits::{Range, Word};

/// How well the ISA page settles a field's position on USSE2.
///
/// The page's own tags map onto these: anything it settles on the hardware or
/// by a varied test is [`Status::Confirmed`]; its corpus, rewrite and
/// usse1-fit evidence, and its "probable" fields, are [`Status::Probable`];
/// "unconfirmed" and "guess" are [`Status::Guessed`].
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Status {
    /// Confirmed: the page settles the field, on the hardware or by a test.
    Confirmed,
    /// Probable: the evidence points here but is not unique.
    Probable,
    /// Guessed: the SGX545's layout, or a form the page leaves undescribed.
    Guessed,
}

impl Status {
    /// Parse the one-letter status of a field.
    pub fn parse(c: char) -> Option<Status> {
        match c {
            'c' | 'C' => Some(Status::Confirmed),
            'p' | 'P' => Some(Status::Probable),
            'g' | 'G' => Some(Status::Guessed),
            _ => None,
        }
    }

    /// The letter the definitions file writes for this status.
    pub fn letter(self) -> char {
        match self {
            Status::Confirmed => 'c',
            Status::Probable => 'p',
            Status::Guessed => 'g',
        }
    }

    /// The mark printed after a value of this status: none, `~` or `?`.
    pub fn marker(self) -> &'static str {
        match self {
            Status::Confirmed => "",
            Status::Probable => "~",
            Status::Guessed => "?",
        }
    }
}

/// One fixed bit pattern: a range of bits and the value they must hold.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Fixed {
    /// The bits that are fixed.
    pub range: Range,
    /// The value they must hold, the range's low bit as the least significant.
    pub value: u32,
}

impl Fixed {
    /// Whether a word holds this pattern's value.
    pub fn matches(self, word: &Word) -> bool {
        self.range.extract(word) == self.value
    }
}

/// One argument of an instruction form.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Field {
    /// The argument's name, printed before its value.
    pub name: String,
    /// The bits it reads; several ranges concatenate into one value.
    pub ranges: Vec<Range>,
    /// How well the page settles this field.
    pub status: Status,
}

impl Field {
    /// The argument's value: each range read out and laid end to end, the
    /// first range as the least significant bits.
    pub fn extract(&self, word: &Word) -> u32 {
        let mut value = 0u32;
        let mut shift = 0u32;
        for range in &self.ranges {
            // A field wider than 32 bits cannot be printed; stop at the last
            // range that still fits rather than wrapping silently.
            if shift >= 32 {
                break;
            }
            let width = range.width();
            if shift + width > 32 {
                break;
            }
            value |= range.extract(word) << shift;
            shift += width;
        }
        value
    }

    /// Every bit this argument covers, as a 64-bit mask.
    pub fn mask64(&self) -> u64 {
        let mut mask = 0u64;
        for range in &self.ranges {
            mask |= range.mask64();
        }
        mask
    }
}

/// One instruction form: a mnemonic, the bits that pick it, its arguments.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Def {
    /// The mnemonic printed when this form matches.
    pub mnemonic: String,
    /// The bits that must match, in file order.
    pub fixed: Vec<Fixed>,
    /// The arguments to print, in file order.
    pub fields: Vec<Field>,
    /// The line of the definitions file this came from, for error messages.
    pub line: usize,
}

impl Def {
    /// Whether every fixed bit of this form matches the word.
    pub fn matches(&self, word: &Word) -> bool {
        self.fixed.iter().all(|f| f.matches(word))
    }

    /// Every bit this form accounts for: its fixed pattern plus its arguments.
    pub fn covered64(&self) -> u64 {
        let mut mask = 0u64;
        for f in &self.fixed {
            mask |= f.range.mask64();
        }
        for field in &self.fields {
            mask |= field.mask64();
        }
        mask
    }
}

/// The whole definitions file, in file order.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Table {
    /// The forms, narrowest first as the file lists them.
    pub defs: Vec<Def>,
}

impl Table {
    /// Parse a definitions file's text.
    ///
    /// Every error names the line it came from.
    pub fn parse(text: &str) -> Result<Table, String> {
        let mut defs = Vec::new();
        for (i, line) in text.lines().enumerate() {
            let lineno = i + 1;
            let trimmed = line.trim();
            // Comments and blank lines carry no form.
            if trimmed.is_empty() || trimmed.starts_with('#') {
                continue;
            }
            defs.push(parse_line(trimmed, lineno)?);
        }
        Ok(Table { defs })
    }

    /// Read and parse a definitions file.
    pub fn load(path: &Path) -> Result<Table, String> {
        let text = fs::read_to_string(path)
            .map_err(|e| format!("cannot read {}: {e}", path.display()))?;
        Table::parse(&text)
    }

    /// How many forms the table holds.
    pub fn len(&self) -> usize {
        self.defs.len()
    }

    /// Whether the table holds no forms.
    pub fn is_empty(&self) -> bool {
        self.defs.is_empty()
    }
}

/// Parse one definition line.
///
/// The token after the mnemonic is the fixed pattern: `-` for nothing, or the
/// first `range=value`. The rest may hold further fixed tokens and arguments
/// in any order; a token with `=` fixes bits, one with `:` is an argument.
fn parse_line(line: &str, lineno: usize) -> Result<Def, String> {
    let mut tokens = line.split_whitespace();
    let mnemonic = tokens
        .next()
        .ok_or_else(|| format!("line {lineno}: empty definition"))?
        .to_string();
    let pattern = tokens
        .next()
        .ok_or_else(|| format!("line {lineno}: {mnemonic} has no fixed pattern"))?;
    // '-' means the form fixes nothing beyond its position in the file.
    let mut fixed: Vec<Fixed> = if pattern == "-" {
        Vec::new()
    } else {
        vec![parse_fixed(pattern, lineno)?]
    };
    let mut fields = Vec::new();
    for token in tokens {
        if token.contains('=') {
            fixed.push(parse_fixed(token, lineno)?);
        } else if token.contains(':') {
            fields.push(parse_field(token, lineno)?);
        } else {
            return Err(format!(
                "line {lineno}: '{token}' is neither range=value nor name:bits"
            ));
        }
    }
    Ok(Def {
        mnemonic,
        fixed,
        fields,
        line: lineno,
    })
}

/// Parse one `range=value` token of a fixed pattern.
fn parse_fixed(token: &str, lineno: usize) -> Result<Fixed, String> {
    let (name, value) = token
        .split_once('=')
        .ok_or_else(|| format!("line {lineno}: '{token}' is not range=value"))?;
    let range = Range::parse(name).map_err(|e| format!("line {lineno}: {e}"))?;
    let value = parse_value(value).map_err(|e| format!("line {lineno}: {e}"))?;
    // The value must fit the range, or no word could ever match it.
    let width = range.width();
    if width < 32 && value >= (1u32 << width) {
        return Err(format!(
            "line {lineno}: {token} does not fit {} bits",
            width
        ));
    }
    Ok(Fixed { range, value })
}

/// Parse a fixed value: `0x` for hex, otherwise decimal.
fn parse_value(text: &str) -> Result<u32, String> {
    if let Some(hex) = text
        .strip_prefix("0x")
        .or_else(|| text.strip_prefix("0X"))
    {
        u32::from_str_radix(hex, 16).map_err(|_| format!("'{text}' is not hex"))
    } else {
        text.parse::<u32>().map_err(|_| format!("'{text}' is not a number"))
    }
}

/// Parse one `name:bits[:status]` argument.
fn parse_field(token: &str, lineno: usize) -> Result<Field, String> {
    let mut parts = token.split(':');
    let name = parts
        .next()
        .filter(|s| !s.is_empty())
        .ok_or_else(|| format!("line {lineno}: '{token}' has no argument name"))?
        .to_string();
    let bits = parts
        .next()
        .filter(|s| !s.is_empty())
        .ok_or_else(|| format!("line {lineno}: '{token}' has no bits"))?;
    // Several ranges concatenate into one value: 'l28,l30'.
    let mut ranges: Vec<Range> = Vec::new();
    for piece in bits.split(',') {
        let range = Range::parse(piece).map_err(|e| format!("line {lineno}: {e}"))?;
        // Two ranges of one argument may not share a bit.
        if let Some(clash) = ranges.iter().find(|r| r.overlaps(range)) {
            return Err(format!(
                "line {lineno}: argument '{name}' repeats bit {} of {clash}",
                range
            ));
        }
        ranges.push(range);
    }
    // The status is optional; left out it is taken as guessed.
    let status = match parts.next() {
        Some(s) => {
            let mut chars = s.chars();
            let c = chars
                .next()
                .ok_or_else(|| format!("line {lineno}: '{token}' has an empty status"))?;
            if chars.next().is_some() {
                return Err(format!("line {lineno}: '{token}' has a bad status '{s}'"));
            }
            Status::parse(c).ok_or_else(|| {
                format!("line {lineno}: '{token}' has an unknown status '{c}'")
            })?
        }
        None => Status::Guessed,
    };
    if parts.next().is_some() {
        return Err(format!("line {lineno}: '{token}' has too many parts"));
    }
    Ok(Field {
        name,
        ranges,
        status,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_statuses() {
        assert_eq!(Status::parse('c'), Some(Status::Confirmed));
        assert_eq!(Status::parse('p'), Some(Status::Probable));
        assert_eq!(Status::parse('g'), Some(Status::Guessed));
        assert_eq!(Status::parse('x'), None);
        assert_eq!(Status::Confirmed.marker(), "");
        assert_eq!(Status::Probable.marker(), "~");
        assert_eq!(Status::Guessed.marker(), "?");
    }

    #[test]
    fn parses_a_full_line() {
        // The end-of-program nop: class 0x1f, flow-control group, op 5, h18.
        let text = "nop h27-31=0x1f h20-22=0 h6-8=5 end:h18:c nosched:h11:c";
        let table = Table::parse(text).unwrap();
        assert_eq!(table.len(), 1);
        let def = &table.defs[0];
        assert_eq!(def.mnemonic, "nop");
        assert_eq!(def.fixed.len(), 3);
        assert_eq!(def.fixed[0].range, Range::parse("h27-31").unwrap());
        assert_eq!(def.fixed[0].value, 0x1f);
        assert_eq!(def.fixed[2].value, 5);
        assert_eq!(def.fields.len(), 2);
        assert_eq!(def.fields[0].name, "end");
        assert_eq!(def.fields[0].status, Status::Confirmed);
        assert_eq!(def.fields[1].name, "nosched");
    }

    #[test]
    fn skips_comments_and_blanks() {
        let text = "# a comment\n\nnop h27-31=0x1f\n# another\n";
        let table = Table::parse(text).unwrap();
        assert_eq!(table.len(), 1);
    }

    #[test]
    fn a_dash_fixes_nothing() {
        let table = Table::parse("lapc -").unwrap();
        assert!(table.defs[0].fixed.is_empty());
        assert!(table.defs[0].fields.is_empty());
    }

    #[test]
    fn parses_concatenated_ranges() {
        let table = Table::parse("fma - src:l28,l30:p").unwrap();
        let field = &table.defs[0].fields[0];
        assert_eq!(field.ranges.len(), 2);
        assert_eq!(field.ranges[0], Range::parse("l28").unwrap());
        assert_eq!(field.ranges[1], Range::parse("l30").unwrap());
    }

    #[test]
    fn a_missing_status_is_guessed() {
        let table = Table::parse("x - dst:l21-27").unwrap();
        assert_eq!(table.defs[0].fields[0].status, Status::Guessed);
    }

    #[test]
    fn rejects_bad_lines() {
        // No fixed pattern at all.
        assert!(Table::parse("nop").is_err());
        // A fixed token that is not range=value.
        assert!(Table::parse("nop h27-31").is_err());
        // A value wider than its range.
        assert!(Table::parse("nop h6-8=9").is_err());
        // A field with no bits.
        assert!(Table::parse("nop - dst:").is_err());
        // A field whose ranges overlap.
        assert!(Table::parse("nop - src:l0-6,l5-9").is_err());
        // An unknown status letter.
        assert!(Table::parse("nop - dst:l0-6:z").is_err());
        // A status longer than one letter.
        assert!(Table::parse("nop - dst:l0-6:cc").is_err());
        // A token that is neither a fixed pattern nor an argument.
        assert!(Table::parse("nop - dst").is_err());
    }

    #[test]
    fn takes_fixed_tokens_after_the_first() {
        // Several range=value tokens make one pattern.
        let table = Table::parse("br h27-31=0x1f h20-22=0 h6-8=1 target:l0-19:c").unwrap();
        assert_eq!(table.defs[0].fixed.len(), 3);
        assert_eq!(table.defs[0].fields.len(), 1);
    }

    #[test]
    fn errors_name_the_line() {
        let err = Table::parse("# ok\nnop h27-31\n").unwrap_err();
        assert!(err.contains("line 2"), "{err}");
    }

    #[test]
    fn matching_reads_the_fixed_bits() {
        let table = Table::parse("nop h27-31=0x1f h18=1 end:h18:c").unwrap();
        let def = &table.defs[0];
        // The hardware's end-of-program nop.
        let word = Word::parse("00000000", "f8040140").unwrap();
        assert!(def.matches(&word));
        assert_eq!(def.fields[0].extract(&word), 1);
        // A nop without h18 does not match.
        let plain = Word::parse("00000000", "f8000140").unwrap();
        assert!(!def.matches(&plain));
    }

    #[test]
    fn coverage_covers_fixed_and_fields() {
        let table = Table::parse("nop h27-31=0x1f h6-8=5 end:h18:c").unwrap();
        let def = &table.defs[0];
        let mask = def.covered64();
        // h27-31 (mask bits 59..63), h6-8 (mask bits 38..40) and h18 (50).
        assert!(mask & (0x1f_u64 << 59) != 0);
        assert!(mask & (0x7_u64 << 38) != 0);
        assert!(mask & (1_u64 << 50) != 0);
        // l0 is covered by nothing here.
        assert_eq!(mask & 1, 0);
    }

    #[test]
    fn a_field_lays_its_ranges_end_to_end() {
        // The ranges pack end to end: l28 is bit 0 of the value, l30 bit 1.
        let table = Table::parse("fma - src:l28,l30:p").unwrap();
        let word = Word::parse("40000000", "00000000").unwrap(); // l30 set
        assert_eq!(table.defs[0].fields[0].extract(&word), 2);
        let word2 = Word::parse("10000000", "00000000").unwrap(); // l28 set
        assert_eq!(table.defs[0].fields[0].extract(&word2), 1);
    }
}