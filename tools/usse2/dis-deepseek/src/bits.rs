//! Bit ranges and extraction for the 64-bit USSE2 word.
//!
//! An instruction is two 32-bit halves. Bit `n` of the LOW word is `l<n>`,
//! bit `n` of the HIGH word is `h<n>`. A bit is named by a `Side` and a
//! position 0-31. A range is written `l28-31` or `h3`; it is always the
//! low bit first, so a range `a-b` holds bits a..b with a <= b in the
//! field's numbering scheme (the scheme decides which end is the LSB).

use std::fmt;

/// Which 32-bit half of the 64-bit instruction word a bit lives in.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Side {
    /// The low word, printed first (bit names `l0`-`l31`).
    Low,
    /// The high word, printed second (bit names `h0`-`h31`).
    High,
}

impl Side {
    /// The single-letter prefix used in bit names.
    pub fn letter(self) -> char {
        match self {
            Side::Low => 'l',
            Side::High => 'h',
        }
    }

    /// Parse the prefix of a bit name; anything but `l` or `h` is `None`.
    pub fn from_letter(c: char) -> Option<Side> {
        match c {
            'l' => Some(Side::Low),
            'h' => Some(Side::High),
            _ => None,
        }
    }
}

impl fmt::Display for Side {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.letter())
    }
}

/// One half-word holding a contiguous run of bits, `lo..=hi` (lo <= hi).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Range {
    /// The half-word the run lives in.
    pub side: Side,
    /// The lowest bit number of the run.
    pub lo: u8,
    /// The highest bit number of the run.
    pub hi: u8,
}

impl Range {
    /// Build a range, rejecting empty runs and positions past bit 31.
    pub fn new(side: Side, lo: u8, hi: u8) -> Option<Range> {
        if lo > hi || hi > 31 {
            None
        } else {
            Some(Range { side, lo, hi })
        }
    }

    /// The number of bits the run holds.
    pub fn width(self) -> u32 {
        u32::from(self.hi - self.lo) + 1
    }

    /// A mask with the run's bits set (in the 32-bit half-word).
    pub fn mask(self) -> u32 {
        // width is 1..=32; `<< 32` overflows, so a full word is all ones.
        let w = self.width();
        if w == 32 { u32::MAX } else { ((1u32 << w) - 1) << self.lo }
    }
}

impl fmt::Display for Range {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.lo == self.hi {
            write!(f, "{}{}", self.side, self.lo)
        } else {
            write!(f, "{}{}-{}", self.side, self.lo, self.hi)
        }
    }
}

/// One 64-bit USSE2 instruction word, with helpers for its halves.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Word {
    /// The low 32 bits, printed first in the input file.
    pub low: u32,
    /// The high 32 bits, printed second.
    pub high: u32,
}

impl Word {
    /// Make a word from its two halves.
    pub fn new(low: u32, high: u32) -> Word {
        Word { low, high }
    }

    /// The requested half-word.
    pub fn half(&self, side: Side) -> u32 {
        match side {
            Side::Low => self.low,
            Side::High => self.high,
        }
    }

    /// The bits of a single range, right-aligned (bit `lo` of the range lands in bit 0).
    pub fn extract(&self, r: Range) -> u64 {
        u64::from((self.half(r.side) & r.mask()) >> r.lo)
    }

    /// One bit, as 0 or 1.
    pub fn bit(&self, side: Side, n: u8) -> u64 {
        u64::from((self.half(side) >> n) & 1)
    }

    /// Store `value` into the bits of `r`. Any bits of `value` past the run's
    /// width are dropped. Used by the tests to build words from the page's facts.
    pub fn set(&mut self, r: Range, value: u32) {
        let half = match r.side {
            Side::Low => &mut self.low,
            Side::High => &mut self.high,
        };
        let mask = r.mask();
        *half = (*half & !mask) | ((value << r.lo) & mask);
    }
}

/// Parse a bit name or range such as `l0`, `h27-31` or `h3`.
///
/// `l30-31` and `l30-29` mean the same run (lo, hi in either order); the
/// lower position is always the LSB of the field.
pub fn parse_range(s: &str) -> Option<Range> {
    let (side, rest) = parse_side(s)?;
    match rest.split_once('-') {
        None => Range::new(side, parse_pos(rest)?, parse_pos(rest)?),
        Some((a, b)) => {
            let a = parse_pos(a)?;
            let b = parse_pos(b)?;
            Range::new(side, a.min(b), a.max(b))
        }
    }
}

fn parse_side(s: &str) -> Option<(Side, &str)> {
    let mut chars = s.chars();
    let side = Side::from_letter(chars.next()?)?;
    Some((side, chars.as_str()))
}

/// Parse a whole number: decimal, or hex with a `0x` prefix.
pub fn parse_pos_full(s: &str) -> Option<u64> {
    match s.strip_prefix("0x") {
        Some(hex) if !hex.is_empty() => u64::from_str_radix(hex, 16).ok(),
        Some(_) => None,
        None => s.parse().ok(),
    }
}

fn parse_pos(s: &str) -> Option<u8> {
    if s.is_empty() || !s.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    s.parse().ok()
}

/// Parse a bit prefix the way the page writes a field: `l28` is a one-bit run,
/// `l28-30` a three-bit run, and `h3,4` the concatenation of `h3` then `h4`
/// (several runs separated by commas).
pub fn parse_range_list(s: &str) -> Option<Vec<Range>> {
    s.split(',').map(|p| parse_range(p.trim())).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use Side::*;

    fn r(side: Side, lo: u8, hi: u8) -> Range {
        Range::new(side, lo, hi).unwrap()
    }

    #[test]
    fn parses_single_bits() {
        assert_eq!(parse_range("l0"), Some(r(Low, 0, 0)));
        assert_eq!(parse_range("h31"), Some(r(High, 31, 31)));
    }

    #[test]
    fn parses_ranges_either_order() {
        assert_eq!(parse_range("h27-31"), Some(r(High, 27, 31)));
        assert_eq!(parse_range("h31-27"), Some(r(High, 27, 31)));
    }

    #[test]
    fn rejects_bad_ranges() {
        assert_eq!(parse_range("x3"), None);
        assert_eq!(parse_range("l32"), None);
        assert_eq!(parse_range("l"), None);
        assert_eq!(parse_range("h1-"), None);
        assert_eq!(parse_range(""), None);
    }

    #[test]
    fn range_widths_and_masks() {
        assert_eq!(r(Low, 0, 0).width(), 1);
        assert_eq!(r(High, 27, 31).width(), 5);
        assert_eq!(r(Low, 0, 0).mask(), 1);
        assert_eq!(r(High, 27, 31).mask(), 0xf8_00_00_00);
        assert_eq!(r(Low, 0, 31).mask(), u32::MAX);
        assert_eq!(r(Low, 1, 2).mask(), 0b110);
    }

    #[test]
    fn extracts_from_both_halves() {
        // nop [end]: low 0, high f8040140 -> class 0x1f, op 5, h18 set.
        let w = Word::new(0, 0xf804_0140);
        assert_eq!(w.extract(r(High, 27, 31)), 0x1f);
        assert_eq!(w.extract(r(High, 6, 8)), 5);
        assert_eq!(w.bit(High, 18), 1);
        assert_eq!(w.extract(r(Low, 21, 27)), 0);
    }

    #[test]
    fn extracts_low_bits_first() {
        // limm #0xf8000001 (hardware): l31 set, the rest of the immediate 0.
        let mut w = Word::new(0, 0xfc00_0000);
        w.low = 0x8000_0000;
        assert_eq!(w.extract(r(Low, 20, 20)), 0);
        w.set(r(Low, 13, 13), 1);
        assert_eq!(w.extract(r(Low, 13, 13)), 1);
        assert_eq!(w.low, 0x8000_2000);
    }

    #[test]
    fn set_round_trips_and_clips() {
        let mut w = Word::new(0, 0);
        w.set(r(High, 2, 3), 0xff);
        assert_eq!(w.extract(r(High, 2, 3)), 3);
        w.set(r(High, 2, 3), 0);
        assert_eq!(w.high, 0);
    }

    #[test]
    fn concatenation_lists_parse() {
        let rs = parse_range_list("l28,l30").unwrap();
        assert_eq!(rs, vec![r(Low, 28, 28), r(Low, 30, 30)]);
        assert!(parse_range_list("l28,hx").is_none());
    }

    #[test]
    fn display_matches_input() {
        assert_eq!(r(High, 27, 31).to_string(), "h27-31");
        assert_eq!(r(Low, 30, 30).to_string(), "l30");
    }
}
