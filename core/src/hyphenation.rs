//! Where English words may be divided at the end of a line (justified text),
//! by TeX's patterns for American English, which the hypher crate carries.

use hypher::{Lang, hyphenate_bounded};

/// The fewest letters before and after a hyphen: TeX's for English.
const LEFT: usize = 2;
const RIGHT: usize = 3;

/// A character that ties words into a name (a path, an address, an
/// identifier) rather than a sentence.
fn ties(unit: u16) -> bool {
    matches!(u8::try_from(unit), Ok(b'_' | b'/' | b'\\' | b'.' | b'@' | b'#' | b'&' | b'=' | b'~' | b':'))
}

fn letter_or_digit(unit: u16) -> bool {
    char::from_u32(u32::from(unit)).is_some_and(char::is_alphanumeric)
}

/// The places in `text` (UTF-16 offsets, ascending) where a word may be
/// divided. Words that are not plain English prose are left whole: with
/// other letters than a to z, capitals after the first letter, next to a
/// digit, part of a name such as a path, or with a hyphen of their own (a
/// line ends there instead, as TeX has it).
pub(crate) fn points(text: &[u16]) -> Vec<u32> {
    let letter = |unit: u16| u8::try_from(unit).is_ok_and(|b| b.is_ascii_alphabetic());
    let mut result = Vec::new();
    let mut word = String::new();
    let mut at = 0;
    while at < text.len() {
        if !letter(text[at]) {
            at += 1;
            continue;
        }
        let start = at;
        word.clear();
        while at < text.len() && letter(text[at]) {
            word.push(char::from(text[at] as u8));
            at += 1;
        }
        if word.len() < LEFT + RIGHT || word.bytes().skip(1).any(|b| b.is_ascii_uppercase()) {
            continue;
        }
        let joins = |unit: Option<&u16>, beyond: Option<&u16>| {
            unit.is_some_and(|&unit| {
                letter_or_digit(unit)
                    || unit == u16::from(b'-')
                    || (ties(unit) && beyond.is_some_and(|&next| letter_or_digit(next) || ties(next)))
            })
        };
        let before = start.checked_sub(1).and_then(|i| text.get(i));
        let earlier = start.checked_sub(2).and_then(|i| text.get(i));
        // (A tie before a word needs nothing before it: ".profile", "/usr".)
        if joins(before, earlier) || before.is_some_and(|&unit| ties(unit)) || joins(text.get(at), text.get(at + 1)) {
            continue;
        }
        let mut offset = start;
        for syllable in hyphenate_bounded(&word, Lang::English, LEFT, RIGHT) {
            offset += syllable.len();
            if offset < at {
                result.push(offset as u32);
            }
        }
    }
    result
}

#[cfg(test)]
mod tests {
    use super::points;

    fn divided(text: &str) -> String {
        let units: Vec<u16> = text.encode_utf16().collect();
        let points = points(&units);
        let mut out = Vec::new();
        for (i, unit) in units.iter().enumerate() {
            if points.contains(&(i as u32)) {
                out.push(u16::from(b'-'));
            }
            out.push(*unit);
        }
        String::from_utf16(&out).unwrap()
    }

    #[test]
    fn divides_english_words() {
        assert_eq!(divided("justification of considerable paragraphs"), "jus-ti-fi-ca-tion of con-sid-er-able para-graphs");
        assert_eq!(divided("Automatic, (automatic) \u{201c}automatic.\u{201d}"), "Au-to-matic, (au-to-matic) \u{201c}au-to-matic.\u{201d}");
        // Offsets are UTF-16 units.
        assert_eq!(divided("\u{1f600} paragraph"), "\u{1f600} para-graph");
    }

    #[test]
    fn keeps_two_letters_before_and_three_after() {
        for word in divided("abide about alone every many only ever area enough idea again family really").split(' ') {
            let parts: Vec<&str> = word.split('-').collect();
            assert!(parts.len() == 1 || (parts[0].len() >= 2 && parts[parts.len() - 1].len() >= 3), "{word}");
        }
    }

    #[test]
    fn leaves_names_and_other_words_whole() {
        for text in [
            "NOTEPAD", "JavaScript", "configuration2", "2configuration", "my_configuration", "configuration_file",
            "documents/configuration", "/configuration", "configuration.toml", "example.configuration", "someone@example",
            "well-considered", "pr\u{e9}sentation", "\u{444}\u{43e}\u{440}\u{43c}\u{430}\u{442}", "",
        ] {
            assert_eq!(divided(text), text);
        }
    }
}
