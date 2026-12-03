//! Where the pictures of a document are in its source, as the parser reads
//! it: Markdown pictures (`![description](address)` and references) and
//! HTML `<img>` tags in raw HTML, with where each one's description is. Text
//! that only looks like a picture (in code, in an HTML comment, in another
//! tag's attribute) is not one.

use comrak::nodes::NodeValue;
use comrak::{Arena, parse_document};

use crate::ffi::{PictureSpan, RenderOptions};
use crate::md;

/// A picture in byte offsets of the source.
struct Span {
    start: usize,
    end: usize,
    alt_start: usize,
    alt_end: usize,
    html: bool,
}

/// Index of the `]` that closes the bracket at `open`: brackets inside
/// escaped, balanced or in code spans do not count.
fn closing_bracket(src: &[u8], open: usize, limit: usize) -> Option<usize> {
    let mut depth = 0usize;
    let mut i = open;
    while i < limit {
        match src[i] {
            b'\\' => i += 1,
            b'`' => {
                let mut run = 1;
                while i + run < limit && src[i + run] == b'`' {
                    run += 1;
                }
                // The same run of backticks closes the code span.
                let mut j = i + run;
                let mut end = None;
                while j < limit {
                    if src[j] == b'`' {
                        let mut k = 1;
                        while j + k < limit && src[j + k] == b'`' {
                            k += 1;
                        }
                        if k == run {
                            end = Some(j + k);
                            break;
                        }
                        j += k;
                    } else {
                        j += 1;
                    }
                }
                i = end.map_or(i + run, |e| e) - 1;
            }
            b'[' => depth += 1,
            b']' => {
                depth = depth.checked_sub(1)?;
                if depth == 0 {
                    return Some(i);
                }
            }
            _ => {}
        }
        i += 1;
    }
    None
}

fn is_space(c: u8) -> bool {
    matches!(c, b' ' | b'\t' | b'\n' | b'\r' | b'\x0c')
}

/// An attribute of a tag: where its name is, and its value (with its
/// quotes) if it has one.
struct Attribute {
    name: (usize, usize),
    value: Option<(usize, usize)>,
}

/// A tag read from `src[i..to]`, `i` at its `<`.
struct Tag {
    name: (usize, usize),
    closing: bool,
    end: usize, // Just past its `>`
    attributes: Vec<Attribute>,
}

impl Tag {
    fn is(&self, src: &[u8], name: &[u8]) -> bool {
        src[self.name.0..self.name.1].eq_ignore_ascii_case(name)
    }

    fn attribute<'a>(&'a self, src: &[u8], name: &[u8]) -> Option<&'a Attribute> {
        self.attributes.iter().find(|a| src[a.name.0..a.name.1].eq_ignore_ascii_case(name))
    }
}

/// The tag at `i` (a `<` then a letter, or `</` then one), read with its
/// attributes: quoted values may hold `<` and `>`. None if it is not one.
fn read_tag(src: &[u8], i: usize, to: usize) -> Option<Tag> {
    let closing = src.get(i + 1) == Some(&b'/');
    let name_start = i + 1 + usize::from(closing);
    if name_start >= to || !src[name_start].is_ascii_alphabetic() {
        return None;
    }
    let mut j = name_start;
    while j < to && !is_space(src[j]) && src[j] != b'/' && src[j] != b'>' {
        j += 1;
    }
    let name = (name_start, j);
    let mut attributes = Vec::new();
    while j < to {
        while j < to && (is_space(src[j]) || src[j] == b'/') {
            j += 1;
        }
        if j >= to {
            break;
        }
        if src[j] == b'>' {
            return Some(Tag {
                name,
                closing,
                end: j + 1,
                attributes,
            });
        }
        let attr_start = j;
        while j < to && !is_space(src[j]) && !matches!(src[j], b'/' | b'>' | b'=') {
            j += 1;
        }
        if j == attr_start {
            j += 1; // (A stray "=".)
            continue;
        }
        let attr = (attr_start, j);
        let mut k = j;
        while k < to && is_space(src[k]) {
            k += 1;
        }
        if k < to && src[k] == b'=' {
            k += 1;
            while k < to && is_space(src[k]) {
                k += 1;
            }
            let value_start = k;
            if k < to && (src[k] == b'"' || src[k] == b'\'') {
                let quote = src[k];
                k += 1;
                while k < to && src[k] != quote {
                    k += 1;
                }
                if k >= to {
                    return None; // Not closed: not a tag.
                }
                k += 1;
            } else {
                while k < to && !is_space(src[k]) && src[k] != b'>' {
                    k += 1;
                }
            }
            attributes.push(Attribute {
                name: attr,
                value: Some((value_start, k)),
            });
            j = k;
        } else {
            attributes.push(Attribute { name: attr, value: None });
        }
    }
    None
}

/// The `<img>` tags in raw HTML `src[from..to]`; comments are skipped.
fn html_pictures(src: &[u8], from: usize, to: usize, out: &mut Vec<Span>) {
    let mut i = from;
    while i < to {
        if src[i] != b'<' {
            i += 1;
            continue;
        }
        if src[i..to].starts_with(b"<!--") {
            i = src[i + 4..to]
                .windows(3)
                .position(|w| w == b"-->")
                .map_or(to, |p| i + 4 + p + 3);
            continue;
        }
        let Some(tag) = read_tag(src, i, to) else {
            i += 1;
            continue;
        };
        if !tag.closing && tag.is(src, b"img") {
            // Its description: the whole alt attribute (a value or none);
            // without one, where one goes, after "<img".
            let (alt_start, alt_end) = tag
                .attribute(src, b"alt")
                .map_or((i + 4, i + 4), |a| (a.name.0, a.value.map_or(a.name.1, |v| v.1)));
            out.push(Span {
                start: i,
                end: tag.end,
                alt_start,
                alt_end,
                html: true,
            });
        }
        i = tag.end;
    }
}

/// Byte offset just past the last line of a block node.
fn block_end(starts: &[usize], len: usize, last_line: usize) -> usize {
    starts.get(last_line + 1).copied().unwrap_or(len)
}

pub fn spans(markdown: &str, options: &RenderOptions) -> Vec<PictureSpan> {
    let arena = Arena::new();
    let root = parse_document(&arena, markdown, &md::options(options.math, options.linkify));
    let starts = md::line_starts(markdown);
    let src = markdown.as_bytes();
    let mut found = Vec::new();
    for node in root.descendants() {
        let data = node.data();
        match &data.value {
            NodeValue::Image(_) => {
                let (Some(start), Some(last)) = (
                    md::byte_offset(&starts, data.sourcepos.start),
                    md::byte_offset(&starts, data.sourcepos.end),
                ) else {
                    continue;
                };
                let end = (last + 1).min(src.len());
                if src.get(start) != Some(&b'!') || src.get(start + 1) != Some(&b'[') {
                    continue;
                }
                let Some(close) = closing_bracket(src, start + 1, end) else {
                    continue;
                };
                found.push(Span {
                    start,
                    end,
                    alt_start: start + 2,
                    alt_end: close,
                    html: false,
                });
            }
            NodeValue::HtmlBlock(_) => {
                let (first, last) = md::line_range(node);
                let Some(&from) = starts.get(first) else {
                    continue;
                };
                let from = from + data.sourcepos.start.column.saturating_sub(1);
                html_pictures(src, from, block_end(&starts, src.len(), last), &mut found);
            }
            NodeValue::HtmlInline(_) => {
                let (Some(from), Some(last)) = (
                    md::byte_offset(&starts, data.sourcepos.start),
                    md::byte_offset(&starts, data.sourcepos.end),
                ) else {
                    continue;
                };
                html_pictures(src, from, (last + 1).min(src.len()), &mut found);
            }
            _ => {}
        }
    }
    found.retain(|s| {
        s.start < s.end
            && s.alt_start <= s.alt_end
            && [s.start, s.end, s.alt_start, s.alt_end]
                .iter()
                .all(|&b| markdown.is_char_boundary(b))
    });
    found.sort_by_key(|s| s.start);
    found.dedup_by_key(|s| s.start);

    // Byte offsets to UTF-16, in one forward pass over the sorted offsets.
    let mut offsets: Vec<usize> = found
        .iter()
        .flat_map(|s| [s.start, s.end, s.alt_start, s.alt_end])
        .collect();
    offsets.sort_unstable();
    offsets.dedup();
    let mut utf16 = Vec::with_capacity(offsets.len());
    let (mut byte, mut units) = (0usize, 0usize);
    for &o in &offsets {
        units += markdown[byte..o].encode_utf16().count();
        byte = o;
        utf16.push(units);
    }
    let at = |b: usize| utf16[offsets.binary_search(&b).unwrap_or(0)];
    found
        .into_iter()
        .map(|s| PictureSpan {
            start: at(s.start),
            end: at(s.end),
            alt_start: at(s.alt_start),
            alt_end: at(s.alt_end),
            html: s.html,
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn options() -> RenderOptions {
        RenderOptions {
            breaks: false,
            linkify: true,
            typographer: false,
            math: true,
            front_matter: 2,
        }
    }

    /// Each picture as (whole, description) text.
    fn found(doc: &str) -> Vec<(String, String, bool)> {
        let units: Vec<u16> = doc.encode_utf16().collect();
        let text = |a: usize, b: usize| String::from_utf16(&units[a..b]).unwrap();
        spans(doc, &options())
            .into_iter()
            .map(|s| (text(s.start, s.end), text(s.alt_start, s.alt_end), s.html))
            .collect()
    }

    fn md(whole: &str, alt: &str) -> (String, String, bool) {
        (whole.into(), alt.into(), false)
    }

    fn html(whole: &str, alt: &str) -> (String, String, bool) {
        (whole.into(), alt.into(), true)
    }

    #[test]
    fn markdown_pictures_and_their_descriptions() {
        assert_eq!(found("![old](p.png)"), vec![md("![old](p.png)", "old")]);
        assert_eq!(
            found("[![a [n] b](p.png \"T\")](https://x.org)"),
            vec![md("![a [n] b](p.png \"T\")", "a [n] b")]
        );
        assert_eq!(found("![a \\] b](p.png)"), vec![md("![a \\] b](p.png)", "a \\] b")]);
        assert_eq!(found("![a `]` b](p.png)"), vec![md("![a `]` b](p.png)", "a `]` b")]);
        assert_eq!(found("\\![not](x) ![old](p.png)"), vec![md("![old](p.png)", "old")]);
        assert_eq!(found("![](p.png)"), vec![md("![](p.png)", "")]);
        // References: the whole of each form.
        let refs = "![old][pic] ![pic][] ![pic]\n\n[pic]: p.png\n";
        assert_eq!(
            found(refs),
            vec![md("![old][pic]", "old"), md("![pic][]", "pic"), md("![pic]", "pic")]
        );
        // Not defined: not a picture.
        assert!(found("![pic]").is_empty());
    }

    #[test]
    fn only_what_the_parser_reads_as_a_picture() {
        assert!(found("`![a](p.png)`").is_empty());
        assert!(found("```\n![a](p.png)\n```\n").is_empty());
        assert!(found("    ![a](p.png)\n").is_empty());
        assert!(found("<!-- ![a](p.png) <img src=\"p.png\"> -->\n").is_empty());
        assert!(found("$![a](p.png)$").is_empty());
        // A picture's text inside an <img> attribute is part of the tag.
        assert_eq!(
            found("<img title=\"![sample](x)\" src=\"p.png\" alt=\"old\">"),
            vec![html("<img title=\"![sample](x)\" src=\"p.png\" alt=\"old\">", "alt=\"old\"")]
        );
    }

    #[test]
    fn html_pictures_read_quoted_attributes() {
        assert_eq!(
            found("<img src=\"p.png\" alt=\"a>b\" width=\"40\">"),
            vec![html("<img src=\"p.png\" alt=\"a>b\" width=\"40\">", "alt=\"a>b\"")]
        );
        assert_eq!(
            found("<img title='a>b' src=p.png ALT=old>"),
            vec![html("<img title='a>b' src=p.png ALT=old>", "ALT=old")]
        );
        // With no value: the attribute itself.
        assert_eq!(found("<img alt src=x>"), vec![html("<img alt src=x>", "alt")]);
        // None: where one goes.
        let doc = "<img src=\"p.png\">";
        let s = &spans(doc, &options())[0];
        assert_eq!((s.alt_start, s.alt_end), (4, 4));
        // Inline, in a paragraph; and an <img> in another tag's attribute is not one.
        assert_eq!(
            found("Text <img src=\"p.png\" alt=\"x\"> more <a title=\"<img src=q>\">l</a>"),
            vec![html("<img src=\"p.png\" alt=\"x\">", "alt=\"x\"")]
        );
    }

    #[test]
    fn offsets_are_utf16() {
        let doc = "😀 é\n\n![ü😀](p.png)";
        assert_eq!(found(doc), vec![md("![ü😀](p.png)", "ü😀")]);
    }
}
