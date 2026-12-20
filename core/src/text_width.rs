//! How wide diagram text is drawn, measured as usvg will draw it with the
//! app's fonts (`mermaid::fonts`), so that a diagram's boxes fit their text.
//!
//! usvg picks a face for a text's family list and weight with fontdb's
//! query and shapes the text with rustybuzz (kerning, ligatures, accents
//! composed or placed). For the characters that face lacks it shapes the
//! whole text again in the first other face of the database that has the
//! first of them, of the same style, weight or stretch
//! (`usvg::FontResolver::default_fallback_selector`), and takes that face's
//! glyphs where the first had none, and so on. The same is done here, with
//! the same crates, so bold text is measured in Selawik Bold, Greek or
//! Chinese in the system font that will draw it, and every width is the
//! advance usvg lays the text out with.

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
    let find = || {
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
    };
    // A diagram's `font-family` may be as long as its source: such a list is
    // looked up each time, not kept (65 536 of them could take gigabytes).
    if families.len() > MAX_CACHED_FAMILIES {
        return find();
    }
    cached(FACES.get_or_init(Default::default), (families.to_owned(), weight), find)
}

/// Family lists kept, by weight, with the face they give.
static FACES: OnceLock<Mutex<HashMap<(String, u16), Option<fontdb::ID>>>> = OnceLock::new();

/// Longest family list kept (bytes); the app's own is under 200.
const MAX_CACHED_FAMILIES: usize = 256;

/// Faces a text may fall back to besides its own, at most: each is found by
/// reading the database's faces in turn (hundreds on a desktop), so text in
/// many scripts would otherwise take that many times as long. Text in more
/// scripts than this, all missing from Selawik, is measured with `.notdef`'s
/// width for the rest.
const MAX_FALLBACK_FACES: usize = 8;

/// A glyph as shaped: its id (0: none in the face), its advance in font
/// units, its face's units per em, and where in the text its characters
/// start (bytes).
#[derive(Clone, Copy)]
struct Glyph {
    id: u32,
    advance: i32,
    per_em: u16,
    cluster: usize,
}

/// How text is set, besides its face: CSS weight and size (pixels), which
/// usvg also hands to variable fonts' `wght` and `opsz` axes.
#[derive(Clone, Copy)]
struct Setting {
    weight: u16,
    font_size: f32,
}

/// `text` shaped in `face` as usvg shapes it (`shape_text_with_font`):
/// rustybuzz, kerning on, a variable font at the weight (unless normal) and,
/// if it has the axis, the optical size, in the left-to-right or
/// right-to-left runs the Unicode bidirectional algorithm finds.
fn shape(db: &fontdb::Database, face: fontdb::ID, text: &str, setting: Setting) -> Option<Vec<Glyph>> {
    db.with_face_data(face, |data, index| {
        let mut font = rustybuzz::Face::from_slice(data, index)?;
        let mut variations = Vec::new();
        if setting.weight != 400 {
            variations.push(rustybuzz::Variation { tag: ttf_parser::Tag::from_bytes(b"wght"), value: f32::from(setting.weight) });
        }
        let opsz = ttf_parser::Tag::from_bytes(b"opsz");
        if font.tables().fvar.is_some_and(|fvar| fvar.axes.into_iter().any(|axis| axis.tag == opsz)) {
            variations.push(rustybuzz::Variation { tag: opsz, value: setting.font_size });
        }
        if !variations.is_empty() {
            font.set_variations(&variations);
        }
        let per_em = u16::try_from(font.units_per_em()).unwrap_or(1).max(1);
        let bidi = unicode_bidi::BidiInfo::new(text, Some(unicode_bidi::Level::ltr()));
        let paragraph = bidi.paragraphs.first()?;
        let (levels, runs) = bidi.visual_runs(paragraph, paragraph.range.clone());
        let mut glyphs = Vec::new();
        for run in runs {
            let part = &text[run.clone()];
            if part.is_empty() {
                continue;
            }
            let mut buffer = rustybuzz::UnicodeBuffer::new();
            buffer.push_str(part);
            buffer.set_direction(if levels[run.start].is_ltr() {
                rustybuzz::Direction::LeftToRight
            } else {
                rustybuzz::Direction::RightToLeft
            });
            let shaped = rustybuzz::shape(&font, &[], buffer);
            glyphs.extend(
                shaped
                    .glyph_infos()
                    .iter()
                    .zip(shaped.glyph_positions())
                    .map(|(info, position)| Glyph {
                        id: info.glyph_id,
                        advance: position.x_advance,
                        per_em,
                        cluster: run.start + info.cluster as usize,
                    }),
            );
        }
        Some(glyphs)
    })
    .flatten()
}

/// `text` shaped as usvg draws it when set in `base`: in `base`, then where
/// glyphs are missing in the face it falls back to for the first of them
/// (the whole text shaped again: all of it if that face has every glyph,
/// else its glyphs where `base` had none, unless it makes a different
/// number of glyphs, when usvg stops), and so on; what is still missing is
/// `.notdef`, as usvg draws it.
fn shaped(db: &fontdb::Database, base: fontdb::ID, text: &str, setting: Setting) -> Vec<Glyph> {
    let mut glyphs = shape(db, base, text, setting).unwrap_or_default();
    let mut used = vec![base];
    while used.len() <= MAX_FALLBACK_FACES {
        // The first character of the first missing glyph's cluster, as usvg
        // finds it.
        let Some(missing) = glyphs.iter().find(|glyph| glyph.id == 0) else { break };
        let Some(c) = text.get(missing.cluster..).and_then(|rest| rest.chars().next()) else { break };
        let Some(face) = fallback(db, &used, c) else { break };
        let again = shape(db, face, text, setting).unwrap_or_default();
        if again.iter().all(|glyph| glyph.id != 0) {
            glyphs = again;
            break;
        }
        if again.len() != glyphs.len() {
            break;
        }
        for (glyph, other) in glyphs.iter_mut().zip(&again) {
            if glyph.id == 0 && other.id != 0 {
                *glyph = *other;
            }
        }
        used.push(face);
    }
    glyphs
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct ScanBudget {
    missing: usize,
    present: usize,
    refused: bool,
}

// Both the layout callbacks and usvg run synchronously on the render thread.
thread_local! {
    static SCANS: std::cell::Cell<Option<ScanBudget>> = const { std::cell::Cell::new(None) };
}

pub(crate) fn with_scan_budget<T>(render: impl FnOnce() -> T) -> T {
    struct Restore(Option<ScanBudget>);
    impl Drop for Restore {
        fn drop(&mut self) {
            SCANS.set(self.0);
        }
    }
    let _restore = Restore(SCANS.replace(Some(ScanBudget { missing: 64, present: 2048, refused: false })));
    render()
}

pub(crate) fn scan_refused() -> bool {
    SCANS.get().is_some_and(|budget| budget.refused)
}

/// Same selection order and style filter as usvg. A style mismatch or
/// already-used face can still have the glyph, so check those faces too
/// before declaring a character absent from the entire shared database.
pub(crate) fn fallback(db: &fontdb::Database, used: &[fontdb::ID], c: char) -> Option<fontdb::ID> {
    type Cache = Mutex<HashMap<(Vec<fontdb::ID>, char), Option<fontdb::ID>>>;
    static FALLBACKS: OnceLock<Cache> = OnceLock::new();
    static MISSING: OnceLock<Mutex<std::collections::HashSet<char>>> = OnceLock::new();
    let missing = MISSING.get_or_init(Default::default);
    if missing.lock().is_ok_and(|set| set.contains(&c)) {
        return None;
    }
    let cache = FALLBACKS.get_or_init(Default::default);
    let key = (used.to_vec(), c);
    if let Some(&found) = cache.lock().ok().as_ref().and_then(|map| map.get(&key)) {
        return found;
    }
    let base = db.face(*used.first()?)?;
    // Cache hits need no allowance. Once either limit is reached we
    // cannot tell which kind the next lookup is without another scan.
    if let Some(mut budget) = SCANS.get()
        && (budget.missing == 0 || budget.present == 0)
    {
        budget.refused = true;
        SCANS.set(Some(budget));
        return None;
    }
    let mut present = false;
    let found = db.faces().find(|face| {
        let has = db.with_face_data(face.id, |data, index| {
            ttf_parser::Face::parse(data, index).ok().and_then(|parsed| parsed.glyph_index(c)).is_some()
        }).unwrap_or(false);
        present |= has;
        has && !used.contains(&face.id)
            && (face.style == base.style || face.weight == base.weight || face.stretch == base.stretch)
    }).map(|face| face.id);
    if let Some(mut budget) = SCANS.get() {
        if present {
            budget.present -= 1;
        } else {
            budget.missing -= 1;
        }
        SCANS.set(Some(budget));
    }
    if !present {
        if let Ok(mut set) = missing.lock() {
            if set.len() >= MAX_CACHED {
                set.clear();
            }
            set.insert(c);
        }
        return None;
    }
    cached(cache, key, || found)
}

/// Shaped texts, by face, weight, size and text: merman measures the same
/// labels many times over (and their parts as it wraps them), so the short
/// ones are kept, up to `MAX_SHAPED_BYTES` of them in all (then they are
/// let go, as the other caches are when full).
#[derive(Default)]
struct Shaped {
    texts: HashMap<(fontdb::ID, u16, u32, String), std::sync::Arc<Vec<Glyph>>>,
    /// About the memory they take (`shaped_bytes`).
    bytes: usize,
}
static SHAPED: OnceLock<Mutex<Shaped>> = OnceLock::new();

/// Most memory the shaped texts kept may take: a long label's glyphs take 24
/// bytes each, and merman measures every part of it as it wraps it, so 4096
/// texts of up to 1024 characters could take 100 MB.
const MAX_SHAPED_BYTES: usize = 4 * 1024 * 1024;

/// About the memory a shaped text kept takes: the text, its glyphs, and its
/// share of the map.
fn shaped_bytes(text: &str, glyphs: &[Glyph]) -> usize {
    text.len() + std::mem::size_of_val(glyphs) + 64
}

/// How wide `text` is drawn at `font_size` pixels in `families` (a CSS
/// family list) at CSS `weight`: the advances of its glyphs as usvg shapes
/// it (see `shaped`). Line breaks take no room (lines are measured one at a
/// time); a tab is four spaces, as mermaid-rs-renderer measured.
pub(crate) fn text_width(text: &str, font_size: f32, families: &str, weight: u16) -> f32 {
    // (A diagram's own size past f32's range arrives as infinity.)
    if text.is_empty() || !font_size.is_finite() || font_size <= 0.0 {
        return 0.0;
    }
    let db = mermaid::fonts();
    let Some(base) = base_face(&db, families, weight) else {
        // No font at all (no system fonts, and the bundled ones failed to
        // load): about Selawik's average width.
        return text.chars().count() as f32 * font_size * 0.56;
    };
    let text = text.replace('\n', "").replace('\t', "    ");
    let cache = SHAPED.get_or_init(Default::default);
    let setting = Setting { weight, font_size };
    let key = (base, weight, font_size.to_bits(), text);
    let glyphs = match cache.lock().ok().and_then(|cache| cache.texts.get(&key).cloned()) {
        Some(glyphs) => glyphs,
        None => {
            let glyphs = std::sync::Arc::new(shaped(&db, base, &key.3, setting));
            let bytes = shaped_bytes(&key.3, &glyphs);
            // A budget-limited shaping must never affect a later render.
            if !scan_refused() && key.3.len() <= 1024
                && let Ok(mut cache) = cache.lock()
            {
                if cache.texts.len() >= MAX_CACHED / 16 || cache.bytes + bytes > MAX_SHAPED_BYTES {
                    *cache = Shaped::default();
                }
                // (Unless another thread shaped the same meanwhile.)
                if cache.texts.insert(key, glyphs.clone()).is_none() {
                    cache.bytes += bytes;
                }
            }
            glyphs
        }
    };
    let mut width = 0.0f32;
    for glyph in glyphs.iter() {
        width += glyph.advance as f32 * (font_size / f32::from(glyph.per_em));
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
    fn render_budget_and_missing_cache() {
        // The bundled fonts alone: macOS has a font of last resort with a
        // glyph for every character, so no character is missing there.
        let mut db = fontdb::Database::new();
        for data in mermaid::BUNDLED_FONTS {
            db.load_font_data(data.to_vec());
        }
        let base = base_face(&db, FAMILY, 400).unwrap();
        let c = '\u{10fffd}';
        with_scan_budget(|| {
            assert_eq!(SCANS.get().unwrap().missing, 64);
            assert!(fallback(&db, &[base], c).is_none());
            let left = SCANS.get();
            assert!(fallback(&db, &[base, base], c).is_none());
            assert_eq!(SCANS.get(), left);
            SCANS.set(Some(ScanBudget { missing: 0, ..left.unwrap() }));
            assert!(fallback(&db, &[base], '\u{10fffc}').is_none());
            assert_eq!(mermaid::Stop::default().check(), Err("diagram too large".into()));
        });
        assert_eq!(SCANS.get(), None);
    }

    #[test]
    fn two_hundred_system_glyphs_share_one_render() {
        let db = mermaid::fonts();
        let base = base_face(&db, mermaid::BUNDLED_FAMILY, 400).unwrap();
        let selawik = db.face(base).unwrap();
        let bundled = ttf_parser::Face::parse(include_bytes!("../../resources/fonts/Selawik-Regular.ttf"), 0).unwrap();
        // Discover a supported sample independently of the fallback cache.
        let mut chars = std::collections::BTreeSet::new();
        for face in db.faces() {
            if face.id == base || (face.style != selawik.style && face.weight != selawik.weight && face.stretch != selawik.stretch) {
                continue;
            }
            db.with_face_data(face.id, |data, index| {
                let Ok(font) = ttf_parser::Face::parse(data, index) else { return };
                for c in ('\u{370}'..='\u{52f}').chain('\u{4e00}'..='\u{50ff}').chain('\u{600}'..='\u{9ff}') {
                    if bundled.glyph_index(c).is_none() && font.glyph_index(c).is_some() {
                        chars.insert(c);
                        if chars.len() == 200 {
                            break;
                        }
                    }
                }
            });
            if chars.len() == 200 {
                break;
            }
        }
        if chars.len() < 200 {
            return;
        }
        let text: String = chars.into_iter().collect();
        eprintln!("Checking {} system glyphs", text.chars().count());
        with_scan_budget(|| {
            for c in text.chars() {
                assert!(fallback(&db, &[base], c).is_some(), "{c:?}");
            }
            assert_eq!(SCANS.get().unwrap().missing, 64);
            assert!(mermaid::Stop::default().check().is_ok());
        });
    }

    /// About how much memory the shaped texts kept take: each text, its
    /// glyphs, and the map's own share.
    fn shaped_cache_bytes() -> usize {
        let cache = SHAPED.get_or_init(Default::default).lock().unwrap();
        cache.texts.iter().map(|(key, glyphs)| key.3.len() + glyphs.len() * std::mem::size_of::<Glyph>() + 64).sum()
    }

    /// The shaped texts kept stay within a few megabytes, however long:
    /// two diagrams of 90 labels of about 1000 characters (merman measures
    /// each part of a label as it wraps it) took the app from 26 MB to 110
    /// MB, and kept it there.
    #[test]
    fn the_shaped_texts_kept_are_bounded_in_size() {
        for i in 0..600 {
            let text = format!("{i} {}", "word ".repeat(198));
            assert!(text_width(&text, 16.0, FAMILY, 400) > 0.0);
            let bytes = shaped_cache_bytes();
            assert!(bytes <= MAX_SHAPED_BYTES, "{bytes} bytes after {i} texts");
        }
    }

    /// Nor are long family lists kept: a diagram's `font-family` may be as
    /// long as its source. The face is still the one asked for.
    #[test]
    fn long_family_lists_are_not_kept() {
        assert!(mermaid::FONT_FAMILY.len() <= MAX_CACHED_FAMILIES);
        let db = mermaid::fonts();
        let kept = || FACES.get_or_init(Default::default).lock().unwrap().keys().map(|key| key.0.len()).sum::<usize>();
        let before = kept();
        for i in 0..200 {
            let families = format!("Selawik, {}, \"No such font {i}\"", "\"Missing\", ".repeat(1000));
            assert_eq!(base_face(&db, &families, 400), base_face(&db, "Selawik", 400));
        }
        // (Other tests may keep short ones meanwhile.)
        assert!(kept() < before + 200 * MAX_CACHED_FAMILIES, "{} bytes", kept() - before);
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
        assert_eq!(text_width("abc", f32::INFINITY, FAMILY, 400), 0.0);
        assert_eq!(text_width("abc", -1.0, FAMILY, 400), 0.0);
        assert_eq!(text_width("ab\ncd", 16.0, FAMILY, 400), text_width("abcd", 16.0, FAMILY, 400));
        assert_eq!(text_width("a\tb", 16.0, FAMILY, 400), text_width("a    b", 16.0, FAMILY, 400));
    }

    /// Text is as wide as usvg draws it (its layout box), shaped the same:
    /// English with Selawik's kerning, regular and bold.
    #[test]
    fn widths_are_as_usvg_draws_them() {
        let db = mermaid::fonts();
        let svg = |text: &str, weight: u16| {
            format!(
                "<svg xmlns='http://www.w3.org/2000/svg' width='800' height='100'><text x='0' y='50' font-family=\"{}\" font-size='40' font-weight='{weight}'>{text}</text></svg>",
                FAMILY.replace('"', "&quot;")
            )
        };
        for text in [
            "Visual Notepad",
            "AVATAR, Tower, Yoyo, WAVE",
            "Größe – “naïve” café",
        ] {
            for weight in [400, 700] {
                let options = resvg::usvg::Options { fontdb: db.clone(), ..Default::default() };
                let tree = resvg::usvg::Tree::from_str(&svg(text, weight), &options).unwrap();
                let drawn = tree.root().abs_bounding_box().width();
                let measured = text_width(text, 40.0, FAMILY, weight);
                eprintln!("{text} ({weight}): measured {measured}, drawn {drawn}");
                assert!((measured - drawn).abs() < 0.01, "{text} ({weight}): {measured} vs {drawn}");
            }
        }
        // Private use: no face has it; still room for something.
        assert!(text_width("\u{10FFFD}", 40.0, FAMILY, 400) > 0.0);
    }
}
