//! Where the pictures of a document are in its source, as the parser reads
//! it: Markdown pictures (`![description](address)` and references) and
//! HTML `<img>` tags in raw HTML, with where each one's description is. Text
//! that only looks like a picture (in code, in an HTML comment, in another
//! tag's attribute) is not one.

use std::collections::{HashMap, HashSet};

use comrak::nodes::NodeValue;
use comrak::{Arena, parse_document};

use crate::ffi::{HtmlImage, PictureSpan, RenderOptions};
use crate::md;

/// A picture in byte offsets of the source.
struct Span {
    start: usize,
    end: usize,
    alt_start: usize,
    alt_end: usize,
    html: bool,
    dest: String,
}

/// Finds the `]` that closes a picture's description, as its brackets and
/// code spans pair up. Both are remembered, so that the whole of a source
/// takes time in proportion to its length: a run of backticks that closes
/// no code span is not followed by a read to the end of the picture, and a
/// picture inside another (whose brackets were paired while reading the
/// outer one) is not read again.
struct Brackets {
    /// The starts of the runs of backticks of the source (each as long as
    /// it goes), by their length, in order.
    runs: HashMap<usize, Vec<usize>>,
    /// The runs as (start, length), in order.
    all_runs: Vec<(usize, usize)>,
    /// For a `[` already paired: its `]`, and the end of the picture read.
    paired: HashMap<usize, (usize, usize)>,
    /// How many bytes were read (for the tests).
    read: usize,
}

impl Brackets {
    fn new(src: &[u8]) -> Self {
        let mut runs: HashMap<usize, Vec<usize>> = HashMap::new();
        let mut all_runs = Vec::new();
        let mut i = 0;
        while i < src.len() {
            if src[i] == b'`' {
                let length = src[i..].iter().take_while(|&&c| c == b'`').count();
                runs.entry(length).or_default().push(i);
                all_runs.push((i, length));
                i += length;
            } else {
                i += 1;
            }
        }
        Brackets { runs, all_runs, paired: HashMap::new(), read: src.len() }
    }

    /// The end of the first run of exactly `length` backticks from `from`
    /// on, as read up to `limit` (where a run is cut off); `from` is not in
    /// a run, or is `limit`.
    fn closing_run(&self, from: usize, length: usize, limit: usize) -> Option<usize> {
        let whole = self.runs.get(&length).and_then(|starts| {
            let start = *starts.get(starts.partition_point(|&s| s < from))?;
            (start + length <= limit).then_some(start + length)
        });
        // A longer run cut off by `limit` to `length`: the last before it.
        let cut = {
            let k = self.all_runs.partition_point(|&(s, _)| s < limit);
            k.checked_sub(1)
                .map(|k| self.all_runs[k])
                .filter(|&(s, l)| s >= from && s + l > limit && limit - s == length)
                .map(|_| limit)
        };
        match (whole, cut) {
            (Some(a), Some(b)) => Some(a.min(b)),
            (a, b) => a.or(b),
        }
    }

    /// Index of the `]` that closes the bracket at `open`, reading no
    /// further than `limit`: brackets inside escaped, balanced or in code
    /// spans do not count.
    fn closing(&mut self, src: &[u8], open: usize, limit: usize) -> Option<usize> {
        // Paired while reading a picture around this one, that read to
        // `read_to`: the same as reading it again, if the `]` is before
        // `limit` and no run of backticks is cut off at `limit` (as one
        // ending a picture, at its `)` or `]`, is not). Code spans that
        // close beyond `limit` would have closed past the `]`; ones that
        // did not close by `read_to` do not close by `limit` either.
        if let Some(&(close, read_to)) = self.paired.get(&open) {
            let cut = src.get(limit.wrapping_sub(1)) == Some(&b'`') && src.get(limit) == Some(&b'`');
            if close < limit && limit <= read_to && !cut {
                return Some(close);
            }
        }
        let mut open_brackets: Vec<usize> = Vec::new();
        let mut i = open;
        while i < limit {
            self.read += 1;
            match src[i] {
                b'\\' => i += 1,
                b'`' => {
                    let mut run = 1;
                    while i + run < limit && src[i + run] == b'`' {
                        run += 1;
                    }
                    self.read += run;
                    // The same run of backticks closes the code span.
                    i = self.closing_run(i + run, run, limit).unwrap_or(i + run) - 1;
                }
                b'[' => open_brackets.push(i),
                b']' => {
                    let inner = open_brackets.pop()?;
                    self.paired.insert(inner, (i, limit));
                    if open_brackets.is_empty() {
                        return Some(i);
                    }
                }
                _ => {}
            }
            i += 1;
        }
        None
    }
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

/// Where the next byte of a kind is, from a point on, remembered: a scan
/// made for one tag is not made again for the next.
struct Seek {
    /// No byte of the kind in `from..at`; one at `at` (or none, `at` is `to`).
    from: usize,
    at: usize,
}

impl Seek {
    fn new() -> Self {
        Seek { from: usize::MAX, at: 0 }
    }

    fn find(&mut self, src: &[u8], k: usize, to: usize, hit: fn(u8) -> bool) -> usize {
        if !(self.from <= k && k <= self.at) {
            self.at = src[k.min(to)..to].iter().position(|&c| hit(c)).map_or(to, |p| k + p);
            self.from = k;
        }
        self.at
    }
}

/// Reads tags from `src[..to]`. A tag that turns out not to be one (a quote
/// not closed, no `>`) is read again from the next `<`, which may be inside
/// it; what was read is remembered, so a block of such tags takes time in
/// proportion to its length, not to its square.
struct TagReader<'a> {
    src: &'a [u8],
    to: usize,
    name_end: Seek,
    attribute: Seek,
    attribute_end: Seek,
    not_space: Seek,
    value_end: Seek,
    double_quote: Seek,
    single_quote: Seek,
    /// Points between a tag's attributes from which reading does not reach
    /// a `>`: from there on, whichever tag it is, it is not one.
    dead: HashSet<usize>,
}

impl<'a> TagReader<'a> {
    fn new(src: &'a [u8], to: usize) -> Self {
        TagReader {
            src,
            to,
            name_end: Seek::new(),
            attribute: Seek::new(),
            attribute_end: Seek::new(),
            not_space: Seek::new(),
            value_end: Seek::new(),
            double_quote: Seek::new(),
            single_quote: Seek::new(),
            dead: HashSet::new(),
        }
    }

    /// The tag at `i` (a `<` then a letter, or `</` then one), read with its
    /// attributes: quoted values may hold `<` and `>`. None if it is not one.
    fn read(&mut self, i: usize) -> Option<Tag> {
        let (src, to) = (self.src, self.to);
        let closing = src.get(i + 1) == Some(&b'/');
        let name_start = i + 1 + usize::from(closing);
        if name_start >= to || !src[name_start].is_ascii_alphabetic() {
            return None;
        }
        let mut j = self.name_end.find(src, name_start, to, |c| is_space(c) || c == b'/' || c == b'>');
        let name = (name_start, j);
        let mut attributes = Vec::new();
        let mut between = Vec::new();
        while !self.dead.contains(&j) {
            between.push(j);
            j = self.attribute.find(src, j, to, |c| !is_space(c) && c != b'/');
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
            j = self.attribute_end.find(src, j, to, |c| is_space(c) || matches!(c, b'/' | b'>' | b'='));
            if j == attr_start {
                j += 1; // (A stray "=".)
                continue;
            }
            let attr = (attr_start, j);
            let mut k = self.not_space.find(src, j, to, |c| !is_space(c));
            if k < to && src[k] == b'=' {
                k = self.not_space.find(src, k + 1, to, |c| !is_space(c));
                let value_start = k;
                if k < to && (src[k] == b'"' || src[k] == b'\'') {
                    k = if src[k] == b'"' {
                        self.double_quote.find(src, k + 1, to, |c| c == b'"')
                    } else {
                        self.single_quote.find(src, k + 1, to, |c| c == b'\'')
                    };
                    if k >= to {
                        break; // Not closed: not a tag.
                    }
                    k += 1;
                } else {
                    k = self.value_end.find(src, k, to, |c| is_space(c) || c == b'>');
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
        self.dead.extend(between);
        None
    }
}

/// The value of a tag's attribute without its quotes (entities not
/// decoded); empty if it has none.
fn value(src: &[u8], tag: &Tag, name: &[u8]) -> String {
    tag.attribute(src, name).and_then(|a| a.value).map_or(String::new(), |(a, b)| {
        let quoted = b - a >= 2 && matches!(src[a], b'"' | b'\'') && src[b - 1] == src[a];
        let (a, b) = if quoted { (a + 1, b - 1) } else { (a, b) };
        String::from_utf8_lossy(&src[a..b]).into_owned()
    })
}

/// The first `<img>` shown in `html` (not in a comment, a script or the
/// like), read as html_pictures reads it.
pub fn html_image(html: &str) -> HtmlImage {
    let src = html.as_bytes();
    let mut found = Vec::new();
    html_pictures(src, 0, src.len(), &mut None, &mut found);
    match found.first().and_then(|s| TagReader::new(src, s.end).read(s.start)) {
        Some(tag) => HtmlImage {
            found: true,
            src: value(src, &tag, b"src"),
            alt: value(src, &tag, b"alt"),
        },
        None => HtmlImage {
            found: false,
            src: String::new(),
            alt: String::new(),
        },
    }
}

/// Elements whose content is not shown as HTML: an `<img>` in them is text
/// (or nothing).
const RAW_TEXT: [&[u8]; 9] = [
    b"script", b"style", b"textarea", b"title", b"xmp", b"iframe", b"noembed", b"noframes", b"noscript",
];

/// Where `</name` starts in `src[from..to]`, case-insensitively, followed
/// by a space, `/` or `>` (as HTML ends a script: `</scriptx>` does not).
fn closing_tag(src: &[u8], from: usize, to: usize, name: &[u8]) -> Option<usize> {
    let to = to.min(src.len());
    (from..to).find(|&i| {
        let after = i + 2 + name.len();
        src[i] == b'<'
            && after < to
            && src[i + 1] == b'/'
            && src[i + 2..after].eq_ignore_ascii_case(name)
            && (is_space(src[after]) || src[after] == b'/' || src[after] == b'>')
    })
}

/// The `<img>` tags in raw HTML `src[from..to]`; comments and the content
/// of elements not shown (RAW_TEXT) are skipped. `raw`: such an element
/// open from an earlier piece of HTML (its name), and left open by this one.
fn html_pictures(src: &[u8], from: usize, to: usize, raw: &mut Option<Vec<u8>>, out: &mut Vec<Span>) {
    let mut reader = TagReader::new(src, to);
    let mut i = from;
    while i < to {
        if let Some(name) = raw.as_deref() {
            match closing_tag(src, i, to, name) {
                Some(at) => {
                    *raw = None;
                    i = at;
                }
                None => return,
            }
        }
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
        let Some(tag) = reader.read(i) else {
            i += 1;
            continue;
        };
        if !tag.closing && tag.is(src, b"img") {
            // Its description: the whole alt attribute (a value or none);
            // without one, where one goes, after "<img".
            let (alt_start, alt_end) = tag
                .attribute(src, b"alt")
                .map_or((i + 4, i + 4), |a| (a.name.0, a.value.map_or(a.name.1, |v| v.1)));
            // Its address as written.
            let dest = value(src, &tag, b"src");
            out.push(Span {
                start: i,
                end: tag.end,
                alt_start,
                alt_end,
                html: true,
                dest,
            });
        } else if !tag.closing
            && let Some(name) = RAW_TEXT.iter().find(|name| tag.is(src, name))
        {
            *raw = Some(name.to_vec());
        }
        i = tag.end;
    }
}

/// Byte offset just past the last line of a block node.
fn block_end(starts: &[usize], len: usize, last_line: usize) -> usize {
    starts.get(last_line + 1).copied().unwrap_or(len)
}

pub fn spans(markdown: &str, options: &RenderOptions) -> Vec<PictureSpan> {
    spans_counted(markdown, options, &mut 0)
}

/// `spans`, adding to `read` how many bytes finding the end of pictures'
/// descriptions took reading.
fn spans_counted(markdown: &str, options: &RenderOptions, read: &mut usize) -> Vec<PictureSpan> {
    let arena = Arena::new();
    let root = parse_document(&arena, markdown, &md::options(options.math, options.linkify));
    let starts = md::line_starts(markdown);
    let src = markdown.as_bytes();
    let mut found = Vec::new();
    let mut brackets: Option<Brackets> = None;
    // Each top-level block on its own, as each is rendered on its own.
    for block in root.children() {
        let mut raw: Option<Vec<u8>> = None;
        for node in block.descendants() {
            let data = node.data();
            match &data.value {
                NodeValue::Image(link) => {
                    if raw.is_some() {
                        continue; // (In a script or the like.)
                    }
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
                    let Some(close) = brackets.get_or_insert_with(|| Brackets::new(src)).closing(src, start + 1, end) else {
                        continue;
                    };
                    found.push(Span {
                        start,
                        end,
                        alt_start: start + 2,
                        alt_end: close,
                        html: false,
                        dest: link.url.clone(),
                    });
                }
                NodeValue::HtmlBlock(h) if !h.is_latex() => {
                    let (first, last) = md::line_range(node);
                    let Some(&from) = starts.get(first) else {
                        continue;
                    };
                    let from = from + data.sourcepos.start.column.saturating_sub(1);
                    raw = None; // (A block ends what it opened.)
                    html_pictures(src, from, block_end(&starts, src.len(), last), &mut raw, &mut found);
                }
                NodeValue::HtmlInline(_) => {
                    let (Some(from), Some(last)) = (
                        md::byte_offset(&starts, data.sourcepos.start),
                        md::byte_offset(&starts, data.sourcepos.end),
                    ) else {
                        continue;
                    };
                    html_pictures(src, from, (last + 1).min(src.len()), &mut raw, &mut found);
                }
                _ => {}
            }
        }
    }
    found.retain(|s| {
        s.start < s.end
            && s.alt_start <= s.alt_end
            && [s.start, s.end, s.alt_start, s.alt_end]
                .iter()
                .all(|&b| markdown.is_char_boundary(b))
    });
    *read += brackets.map_or(0, |b| b.read);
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
            dest: s.dest,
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
            diagram: 0,
            algorithm_style: 0,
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
        // Nor in an element whose content is not shown (script, style, ...).
        assert!(found("<script>\nvar s = '<img src=\"p.png\" alt=\"x\">';\n</script>\n").is_empty());
        assert!(found("<style>\n/* <img src=\"p.png\"> */\n</style>\n").is_empty());
        assert!(found("<div>\n<textarea><img src=\"p.png\"></textarea>\n</div>\n").is_empty());
        assert_eq!(found("<script>x</script> <img src=\"p.png\">").len(), 1);
        assert!(found("Text <script>var s = '<img src=\"p.png\">';</script> after.").is_empty());
        assert_eq!(found("Text <script>s</script> and <img src=\"p.png\"> after.").len(), 1);
        assert!(found("<script> ![a](p.png) </script>").is_empty());
        // Only `</script` and a space, `/` or `>` closes it (as in HTML):
        // `</scriptx>` is text inside it.
        assert!(found("<script> </scriptx> <img src=\"evil.png\"> </script>").is_empty());
        assert!(found("<div>\n<style> </styles> <img src=\"p.png\"> </style>\n</div>\n").is_empty());
        assert_eq!(found("<script> </scriptx> </script\t> <img src=\"p.png\">").len(), 1);
        assert_eq!(found("<script> x </SCRIPT/> <img src=\"p.png\">").len(), 1);
        // Never closed in its piece: the rest is hidden.
        assert!(found("<script> </script").is_empty());
        // (Not past its block.)
        assert_eq!(found("<span><script>\n\n![a](p.png)").len(), 1);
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
    fn addresses_as_the_renderer_resolves_them() {
        let dests = |doc: &str| -> Vec<String> { spans(doc, &options()).into_iter().map(|s| s.dest).collect() };
        assert_eq!(dests("![a](p.png) ![b][r]\n\n[r]: <q.png>\n"), vec!["p.png", "q.png"]);
        assert_eq!(dests("<img src='a b.png' alt=x> <img src=c.png>"), vec!["a b.png", "c.png"]);
    }

    #[test]
    fn first_image_attributes() {
        let image = html_image("<!-- <img src=x> --><p><img alt='A \"b\"' src=a.png> <img src=\"c.png\"></p>");
        assert!(image.found);
        assert_eq!((image.src.as_str(), image.alt.as_str()), ("a.png", "A \"b\""));
        assert!(!html_image("<p>none</p>").found);
    }

    /// A tag that is not one (a quote never closed, no `>`) is read again
    /// from the next `<`, but what was read is not read again: a long HTML
    /// block of such tags takes time in proportion to its length.
    #[test]
    fn broken_tags_are_read_in_linear_time() {
        for (name, unit) in [
            ("unclosed quote", "<a x=\""),
            ("unclosed single quote", "<a x='"),
            ("no end", "<a x=y "),
            ("names", "<a<"),
            ("attributes", "<a b"),
            ("closed far away", "<a x=\"<"),
            ("near closes", "<script></scriptx>"),
        ] {
            let tail = if name == "closed far away" { "\" y" } else { "" };
            let doc = format!("<div>\n{}{tail}", unit.repeat(240_000 / unit.len()));
            let start = crate::cpu_time::Instant::now();
            let pictures = found(&doc);
            let took = start.elapsed();
            eprintln!("{name}: {} bytes in {took:?}", doc.len());
            assert!(pictures.is_empty(), "{name}");
            assert!(took.as_secs_f64() < 0.5, "{name}: took {took:?}");
        }
        // And still read as before: a tag in a broken one's quote is one.
        assert_eq!(found("<a x=\"<img src=p.png>").len(), 1);
        assert_eq!(found("<a x=\"<a y='<img src=p.png>").len(), 1);
    }

    /// Pictures inside pictures, and descriptions with many runs of
    /// backticks that close no code span, are read in linear time: each
    /// byte a few times, not once for every picture around it or every run
    /// before it (a 384 KB nest of pictures took 9.2 s, 8 MB of runs 11.5 s
    /// on the GUI thread, twice whenever a caption was saved).
    #[test]
    fn nested_pictures_and_backtick_runs_are_read_in_linear_time() {
        let nested = |n: usize| format!("{}x{}\n", "![".repeat(n), "](u)".repeat(n));
        let runs = |n: usize| {
            let alt: String = (1..=n).map(|i| format!("{} ", "`".repeat(i))).collect();
            format!("![{alt}](u)\n")
        };
        let mut slow = Vec::new();
        let mixed = |n: usize| format!("{}x `` y{}\n", "![a ` ".repeat(n), "](u)".repeat(n));
        for (name, doc, pictures) in [
            ("nested", nested(20_000), 20_000),
            ("runs", runs(1_500), 1),
            ("nested with code", mixed(5_000), 2_500),
        ] {
            let mut read = 0;
            let start = crate::cpu_time::Instant::now();
            let found = spans_counted(&doc, &options(), &mut read);
            let took = start.elapsed();
            eprintln!("{name}: {} bytes, {} pictures, read {read} in {took:?}", doc.len(), found.len());
            assert_eq!(found.len(), pictures, "{name}");
            if read > 4 * doc.len() {
                slow.push(format!("{name}: read {read} bytes of {}", doc.len()));
            }
        }
        assert!(slow.is_empty(), "{slow:?}");
        // The nest's descriptions are still found as before.
        let doc = "![a ![b ![c](u) `]` d](u) e](u)";
        assert_eq!(
            found(doc),
            vec![
                md(doc, "a ![b ![c](u) `]` d](u) e"),
                md("![b ![c](u) `]` d](u)", "b ![c](u) `]` d"),
                md("![c](u)", "c"),
            ]
        );
    }

    /// The `]` closing the bracket at `open`, read plainly (as before
    /// pairings and runs were remembered).
    fn plain_closing(src: &[u8], open: usize, limit: usize) -> Option<usize> {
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

    /// Descriptions end where reading each picture plainly ends them, in
    /// documents of brackets, backticks, escapes and nested pictures.
    #[test]
    fn descriptions_end_as_a_plain_reading_ends_them() {
        let pieces = ["![", "[", "]", "](u)", "`", "``", "\\", "x", " ", "![a](u)", "\n"];
        let mut seed = 12345u64;
        let mut checked = 0;
        for _ in 0..3000 {
            let mut doc = String::new();
            for _ in 0..40 {
                seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
                doc.push_str(pieces[(seed >> 33) as usize % pieces.len()]);
            }
            let src = doc.as_bytes();
            for span in spans(&doc, &options()).into_iter().filter(|s| !s.html) {
                let expected = plain_closing(src, span.start + 1, span.end);
                assert_eq!(Some(span.alt_end), expected, "{doc:?} at {}", span.start);
                checked += 1;
            }
            // And each bracket read on its own, to any end.
            let mut brackets = Brackets::new(src);
            for open in (0..src.len()).filter(|&i| src[i] == b'[') {
                for limit in [src.len(), (open + 7).min(src.len())] {
                    assert_eq!(brackets.closing(src, open, limit), plain_closing(src, open, limit), "{doc:?} {open}..{limit}");
                }
            }
        }
        assert!(checked > 1000, "{checked}");
    }

    #[test]
    fn offsets_are_utf16() {
        let doc = "😀 é\n\n![ü😀](p.png)";
        assert_eq!(found(doc), vec![md("![ü😀](p.png)", "ü😀")]);
    }
}
