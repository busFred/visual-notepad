//! How wide diagram text is drawn, measured in the font usvg will draw it
//! with (`mermaid::fonts`), so that a diagram's boxes fit their text.
//!
//! usvg picks a face for a text's family list and weight with fontdb's
//! query, and for the characters that face lacks, the first other face of
//! the database that has the first of them, of the same style, weight or
//! stretch (`usvg::FontResolver::default_fallback_selector`), and so on. The same choices are
//! made here, so bold text is measured in Selawik Bold and Chinese in the
//! system font that will draw it. Widths are the glyphs' advances without
//! kerning, as mermaid-rs-renderer measured (with the same arithmetic, so
//! Graphviz diagrams keep their sizes); Selawik's kerning only brings
//! letters closer, so text never ends up wider than its box.

use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};

use resvg::usvg::fontdb;

use crate::mermaid;

/// The weight a CSS `font-weight` names: 400 for `normal` or none, 700 for
/// `bold` and `bolder` (Mermaid writes them on normal text), 300 for
/// `lighter`, else the number (1 to 1000).
pub(crate) fn css_weight(value: Option<&str>) -> u16 {
    let value = value.map_or(String::new(), |v| v.trim().to_ascii_lowercase());
    match value.as_str() {
        "" | "normal" => 400,
        "bold" | "bolder" => 700,
        "lighter" => 300,
        other => other.parse::<f32>().ok().filter(|w| w.is_finite()).map_or(400, |w| w.clamp(1.0, 1000.0) as u16),
    }
}

/// Entries kept in each cache below before it is emptied: a diagram uses a
/// handful of family lists and some hundreds of characters, but a document
/// full of different ones must not grow the caches for ever.
const MAX_CACHED: usize = 65_536;

fn cached<K: std::hash::Hash + Eq, V: Copy>(cache: &Mutex<HashMap<K, V>>, key: K, make: impl FnOnce() -> V) -> V {
    if let Some(&found) = cache.lock().ok().as_ref().and_then(|c| c.get(&key)) {
        return found;
    }
    // (Worked out unlocked: another thread may do the same, to the same end.)
    let value = make();
    if let Ok(mut cache) = cache.lock() {
        if cache.len() >= MAX_CACHED {
            cache.clear();
        }
        cache.insert(key, value);
    }
    value
}

/// The face usvg draws text in `families` (a CSS family list) at `weight`
/// with: by fontdb's query, a serif face last, as usvg asks.
fn base_face(db: &fontdb::Database, families: &str, weight: u16) -> Option<fontdb::ID> {
    static FACES: OnceLock<Mutex<HashMap<(String, u16), Option<fontdb::ID>>>> = OnceLock::new();
    cached(FACES.get_or_init(Default::default), (families.to_owned(), weight), || {
        let parsed = svgtypes::parse_font_families(families).unwrap_or_default();
        let mut names: Vec<fontdb::Family> = parsed
            .iter()
            .map(|family| match family {
                svgtypes::FontFamily::Serif => fontdb::Family::Serif,
                svgtypes::FontFamily::SansSerif => fontdb::Family::SansSerif,
                svgtypes::FontFamily::Cursive => fontdb::Family::Cursive,
                svgtypes::FontFamily::Fantasy => fontdb::Family::Fantasy,
                svgtypes::FontFamily::Monospace => fontdb::Family::Monospace,
                svgtypes::FontFamily::Named(name) => fontdb::Family::Name(name),
            })
            .collect();
        names.push(fontdb::Family::Serif);
        db.query(&fontdb::Query { families: &names, weight: fontdb::Weight(weight), ..Default::default() })
    })
}

/// Faces a text may fall back to besides its own, at most: each is found by
/// reading the database's faces in turn (hundreds on a desktop), so text in
/// many scripts would otherwise take that many times as long. Text in more
/// scripts than this, all missing from Selawik, is measured with `.notdef`'s
/// width for the rest.
const MAX_FALLBACK_FACES: usize = 8;

/// The advances of `chars` in `face` (font units, with the face's units per
/// em), `None` for those it has no glyph for: the face's data is read once
/// for all of them, and what was found kept.
fn advances(db: &fontdb::Database, face: fontdb::ID, chars: &[char]) -> Vec<Option<(u16, u16)>> {
    type Cache = Mutex<HashMap<(fontdb::ID, char), Option<(u16, u16)>>>;
    static ADVANCES: OnceLock<Cache> = OnceLock::new();
    let cache = ADVANCES.get_or_init(Default::default);
    let mut found: Vec<Option<Option<(u16, u16)>>> = match cache.lock() {
        Ok(cache) => chars.iter().map(|c| cache.get(&(face, *c)).copied()).collect(),
        Err(_) => vec![None; chars.len()],
    };
    let unknown: Vec<usize> = (0..chars.len()).filter(|&i| found[i].is_none()).collect();
    if !unknown.is_empty() {
        let read = db
            .with_face_data(face, |data, index| {
                let parsed = ttf_parser::Face::parse(data, index).ok();
                unknown
                    .iter()
                    .map(|&i| {
                        let parsed = parsed.as_ref()?;
                        let glyph = parsed.glyph_index(chars[i])?;
                        Some((parsed.glyph_hor_advance(glyph).unwrap_or(0), parsed.units_per_em().max(1)))
                    })
                    .collect::<Vec<_>>()
            })
            .unwrap_or_else(|| vec![None; unknown.len()]);
        if let Ok(mut cache) = cache.lock() {
            if cache.len() + unknown.len() > MAX_CACHED {
                cache.clear();
            }
            for (&i, advance) in unknown.iter().zip(&read) {
                cache.insert((face, chars[i]), *advance);
            }
        }
        for (&i, advance) in unknown.iter().zip(read) {
            found[i] = Some(advance);
        }
    }
    found.into_iter().map(Option::flatten).collect()
}

/// The advance of `.notdef` in `face`, which usvg draws for a character no
/// face has.
fn notdef(db: &fontdb::Database, face: fontdb::ID) -> (u16, u16) {
    static NOTDEF: OnceLock<Mutex<HashMap<fontdb::ID, (u16, u16)>>> = OnceLock::new();
    cached(NOTDEF.get_or_init(Default::default), face, || {
        db.with_face_data(face, |data, index| {
            let parsed = ttf_parser::Face::parse(data, index).ok()?;
            Some((parsed.glyph_hor_advance(ttf_parser::GlyphId(0)).unwrap_or(0), parsed.units_per_em().max(1)))
        })
        .flatten()
        .unwrap_or((0, 1))
    })
}

/// The face usvg falls back to for `c` in text set in `used[0]`, when the
/// faces in `used` lack it: the first other face of the database, of the
/// same style, weight or stretch as `used[0]`, that has it.
fn fallback(db: &fontdb::Database, used: &[fontdb::ID], c: char) -> Option<fontdb::ID> {
    type Cache = Mutex<HashMap<(Vec<fontdb::ID>, char), Option<fontdb::ID>>>;
    static FALLBACKS: OnceLock<Cache> = OnceLock::new();
    cached(FALLBACKS.get_or_init(Default::default), (used.to_vec(), c), || {
        let base = db.face(*used.first()?)?;
        db.faces()
            .filter(|face| !used.contains(&face.id))
            .filter(|face| !(face.style != base.style && face.weight != base.weight && face.stretch != base.stretch))
            .find(|face| {
                db.with_face_data(face.id, |data, index| {
                    ttf_parser::Face::parse(data, index).ok().and_then(|parsed| parsed.glyph_index(c)).is_some()
                })
                .unwrap_or(false)
            })
            .map(|face| face.id)
    })
}

/// How wide `text` is drawn at `font_size` pixels in `families` (a CSS
/// family list) at CSS `weight`. Line breaks take no room (lines are
/// measured one at a time); a tab is four spaces, as mermaid-rs-renderer
/// measured.
///
/// Characters the text's face lacks are measured as usvg draws them: in the
/// face it falls back to for the first of them, which then serves every
/// other one it has; then in the next face for the first still missing,
/// and so on; once no face has one, the rest take `.notdef`'s room.
pub(crate) fn text_width(text: &str, font_size: f32, families: &str, weight: u16) -> f32 {
    if text.is_empty() || !(font_size > 0.0) {
        return 0.0;
    }
    let db = mermaid::fonts();
    let Some(base) = base_face(&db, families, weight) else {
        // No font at all (no system fonts, and the bundled ones failed to
        // load): about Selawik's average width.
        return text.chars().count() as f32 * font_size * 0.56;
    };
    let drawn = |c: char| match c {
        '\n' => None,
        '\t' => Some(' '),
        c => Some(c),
    };
    let mut seen = std::collections::HashSet::new();
    let unique: Vec<char> = text.chars().filter_map(drawn).filter(|c| seen.insert(*c)).collect();
    let mut found: HashMap<char, (u16, u16)> = HashMap::new();
    let mut missing = Vec::new();
    for (c, advance) in unique.iter().zip(advances(&db, base, &unique)) {
        match advance {
            Some(advance) => _ = found.insert(*c, advance),
            None => missing.push(*c),
        }
    }
    let mut used = vec![base];
    while let Some(&first) = missing.first() {
        if used.len() > MAX_FALLBACK_FACES {
            break;
        }
        let Some(face) = fallback(&db, &used, first) else { break };
        for (c, advance) in missing.iter().zip(advances(&db, face, &missing)) {
            if let Some(advance) = advance {
                found.insert(*c, advance);
            }
        }
        missing.retain(|c| !found.contains_key(c));
        used.push(face);
    }
    let notdef = notdef(&db, base);
    let mut width = 0.0f32;
    for c in text.chars() {
        let Some(drawn_as) = drawn(c) else { continue };
        let (units, per_em) = found.get(&drawn_as).copied().unwrap_or(notdef);
        for _ in 0..if c == '\t' { 4 } else { 1 } {
            width += f32::from(units) * (font_size / f32::from(per_em));
        }
    }
    width.max(0.0)
}

#[cfg(test)]
mod tests {
    use super::*;

    const FAMILY: &str = "Selawik, \"Segoe UI\", sans-serif";

    /// Selawik's own advance widths (Qt measures the same in test_theme's
    /// textFontIsBundledSelawikAtAFixedSize), from the bundled files.
    #[test]
    fn widths_are_selawiks_advances_by_weight() {
        assert_eq!(text_width("Visual Notepad", 100.0, FAMILY, 400).round(), mermaid::tests::SELAWIK_SAMPLE_WIDTH);
        assert_eq!(text_width("Visual Notepad", 100.0, mermaid::BUNDLED_FAMILY, 400).round(), mermaid::tests::SELAWIK_SAMPLE_WIDTH);
        // Each weight measured in its own face, from the font files' tables.
        for (weight, file) in [
            (400, &include_bytes!("../../resources/fonts/Selawik-Regular.ttf")[..]),
            (600, &include_bytes!("../../resources/fonts/Selawik-Semibold.ttf")[..]),
            (700, &include_bytes!("../../resources/fonts/Selawik-Bold.ttf")[..]),
        ] {
            let face = ttf_parser::Face::parse(file, 0).unwrap();
            let expected: f32 = "fast_renderer"
                .chars()
                .map(|c| f32::from(face.glyph_hor_advance(face.glyph_index(c).unwrap()).unwrap()) * 16.0 / f32::from(face.units_per_em()))
                .sum();
            let width = text_width("fast_renderer", 16.0, FAMILY, weight);
            assert!((width - expected).abs() < 1e-3, "{weight}: {width} vs {expected}");
        }
        // Bold is wider than regular, by Selawik's own widths.
        let regular = text_width("fast_renderer", 16.0, FAMILY, 400);
        let bold = text_width("fast_renderer", 16.0, FAMILY, 700);
        assert!(bold > regular * 1.03, "{bold} vs {regular}");
    }

    /// Characters no face has cost one search of the faces for the text,
    /// as usvg does, not one each: 2000 of them took 43 s (debug build, a busy
    /// machine with 669 faces), now a fraction of a second.
    #[test]
    fn missing_characters_are_searched_for_once() {
        // (Private use, which no other test measures: not yet cached.)
        let text: String = (0xF8000u32..0xF8000 + 2000).filter_map(char::from_u32).collect();
        let start = crate::cpu_time::Instant::now();
        let width = text_width(&text, 16.0, FAMILY, 400);
        let took = start.elapsed();
        eprintln!("2000 characters no font has: {width} in {took:?}");
        assert!(width > 0.0);
        assert!(took.as_secs_f64() < 1.0, "took {took:?}");
    }

    #[test]
    fn css_weights() {
        for (value, weight) in [
            (None, 400),
            (Some("normal"), 400),
            (Some(" Bold "), 700),
            (Some("bolder"), 700),
            (Some("lighter"), 300),
            (Some("600"), 600),
            (Some("5000"), 1000),
            (Some("nonsense"), 400),
            (Some("NaN"), 400),
        ] {
            assert_eq!(css_weight(value), weight, "{value:?}");
        }
    }

    #[test]
    fn line_breaks_and_tabs() {
        assert_eq!(text_width("", 16.0, FAMILY, 400), 0.0);
        assert_eq!(text_width("abc", 0.0, FAMILY, 400), 0.0);
        assert_eq!(text_width("abc", f32::NAN, FAMILY, 400), 0.0);
        assert_eq!(text_width("ab\ncd", 16.0, FAMILY, 400), text_width("abcd", 16.0, FAMILY, 400));
        assert_eq!(text_width("a\tb", 16.0, FAMILY, 400), text_width("a    b", 16.0, FAMILY, 400));
    }

    /// A character Selawik lacks is measured in the face usvg draws it with
    /// (whatever the system has), not left at a guess; one no font has takes
    /// `.notdef`'s room. usvg's width of a text (its layout box) is the
    /// reference: the same for Selawik's own characters; close for those of
    /// fallback faces, which usvg shapes a run at a time (it may compose
    /// accents, or pick another face for the rest of a run: 4 % wider for
    /// the Greek here), and which depend on the system's fonts.
    #[test]
    fn missing_characters_fall_back_as_usvg_draws_them() {
        let db = mermaid::fonts();
        let svg = |text: &str| {
            format!("<svg xmlns='http://www.w3.org/2000/svg' width='800' height='100'><text x='0' y='50' font-family=\"{}\" font-size='40'>{text}</text></svg>", FAMILY.replace('"', "&quot;"))
        };
        for (text, tolerance) in [("Visual Notepad", 0.001), ("Größe – “naïve” café", 0.001), ("日本語のテキスト", 0.1), ("Ωμέγα", 0.1)] {
            let options = resvg::usvg::Options { fontdb: db.clone(), ..Default::default() };
            let tree = resvg::usvg::Tree::from_str(&svg(text), &options).unwrap();
            let drawn = tree.root().abs_bounding_box().width();
            let measured = text_width(text, 40.0, FAMILY, 400);
            eprintln!("{text}: measured {measured}, drawn {drawn}");
            if drawn > 0.0 {
                assert!((measured - drawn).abs() <= tolerance * drawn, "{text}: {measured} vs {drawn}");
            }
        }
        // Private use: no face has it; still room for something.
        assert!(text_width("\u{10FFFD}", 40.0, FAMILY, 400) > 0.0);
    }
}
