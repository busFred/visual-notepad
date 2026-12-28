//! Splits a Markdown document into top-level blocks with their source lines
//! and renders each block to HTML that Qt's rich text engine understands.
//! Code blocks, display math and front matter are returned as raw text so
//! the C++ side can draw them (syntax highlighting, math, diagrams).

use std::collections::HashMap;
use std::fmt::Write as _;

use comrak::nodes::{AstNode, NodeValue, TableAlignment};
use comrak::{Arena, ReferenceTrace, parse_document_with_references};

use crate::ffi::{Block, BlockKind, RenderOptions};
use crate::{details, links, md};

/// The vn- namespace belongs to the renderer, never the document.
pub(crate) fn document_url(url: &str) -> &str {
    if internal_scheme(url) { "#" } else { url }
}

/// Whether a URL has a scheme starting with `vn-`. A relative link to a file
/// such as `vn-notes.md` has no scheme and stays the document's own.
fn internal_scheme(url: &str) -> bool {
    let trimmed = url.trim_start_matches(|c: char| c.is_whitespace() || c.is_control());
    if !trimmed.get(..3).is_some_and(|prefix| prefix.eq_ignore_ascii_case("vn-")) {
        return false;
    }
    // A scheme ends at the first colon, if no path, query or fragment
    // starts before it.
    trimmed.find([':', '/', '?', '#', '\\']).is_some_and(|at| trimmed.as_bytes()[at] == b':')
}

pub(crate) fn is_remote_scheme(url: &str) -> bool {
    let trimmed = url.trim_start_matches(|c: char| c.is_whitespace() || c.is_control());
    trimmed.get(..5).is_some_and(|p| p.eq_ignore_ascii_case("http:"))
        || trimmed.get(..6).is_some_and(|p| p.eq_ignore_ascii_case("https:"))
}

mod incremental;
pub(crate) mod pseudocode;
mod qt_html;

pub use incremental::{Document, reparse};

pub fn blocks(markdown: &str, options: &RenderOptions) -> Vec<Block> {
    parse(markdown, options).blocks
}

/// What the incremental parser needs to know about a block besides the
/// block itself.
#[derive(Clone, Debug, Default, PartialEq)]
pub(crate) struct Meta {
    /// Slugs of the headings rendered into the block (before any `-N`
    /// suffix), in order.
    slugs: Vec<String>,
    /// Byte offsets in `html` of the source line numbers of task checkboxes
    /// (`vn-task:N`), or `None` when they are not known (the HTML was
    /// rewritten after rendering).
    tasks: Option<Vec<usize>>,
}

pub(crate) struct Parse {
    pub references: ReferenceTrace,
    pub headings: Vec<crate::ffi::Heading>,
    pub blocks: Vec<Block>,
    pub meta: Vec<Meta>,
    /// Byte offset just past the front matter (and a leading BOM), if any.
    pub front_matter_end: Option<usize>,
}

/// Parses and renders a whole document.
pub(crate) fn parse(markdown: &str, options: &RenderOptions) -> Parse {
    if options.diagram != 0 {
        return diagram_file(markdown, options.diagram);
    }
    let arena = Arena::new();
    let mut references = ReferenceTrace::default();
    let root = parse_document_with_references(
        &arena,
        markdown,
        &md::options(options.math, options.linkify),
        None,
        &mut references,
    );
    let starts = md::line_starts(markdown);
    let mut covered = vec![false; starts.len()];

    // comrak moves footnote definitions to the end of the document; the
    // numbering follows their order in the source.
    let mut footnotes: Vec<(usize, String)> = Vec::new();
    for node in root.children() {
        if let NodeValue::FootnoteDefinition(f) = &node.data().value {
            footnotes.push((node.data().sourcepos.start.line, f.name.to_lowercase()));
        }
    }
    footnotes.sort();
    // Name -> number, built once so that each reference is a lookup. A name
    // defined twice keeps its first number.
    let mut numbers: HashMap<String, usize> = HashMap::with_capacity(footnotes.len());
    for (i, (_, name)) in footnotes.into_iter().enumerate() {
        numbers.entry(name).or_insert(i + 1);
    }

    let mut renderer = Html::new(options, &numbers, 0, HashMap::new());
    let mut front_matter_end = None;
    let mut result = Vec::with_capacity(root.children().count());
    for node in root.children() {
        let (first_line, last_line) = md::line_range(node);
        for flag in covered.iter_mut().take(last_line + 1).skip(first_line) {
            *flag = true;
        }
        if let NodeValue::FrontMatter(raw) = &node.data().value {
            // comrak skips one BOM before looking for front matter.
            let bom = markdown.len() - markdown.strip_prefix('\u{feff}').unwrap_or(markdown).len();
            front_matter_end = Some(bom + raw.len());
        }
        renderer.blocks(node, first_line, last_line, |block, meta| result.push((block, meta)));
    }

    // Definitions are not in the tree; they are the leftover lines.
    for def in links::definitions(markdown, &starts, &covered) {
        result.push((
            hidden_block(def.first_line, def.last_line),
            Meta {
                slugs: Vec::new(),
                tasks: Some(Vec::new()),
            },
        ));
    }
    let (blocks, meta) = sort_by_line(result).into_iter().unzip();
    Parse {
        headings: root.descendants().filter_map(crate::heading).collect(),
        references,
        blocks,
        meta,
        front_matter_end,
    }
}

/// See `RenderOptions::algorithm_style`.
pub(crate) fn algorithm_style(markdown: &str) -> u8 {
    let text = markdown.strip_prefix('\u{feff}').unwrap_or(markdown);
    let mut lines = text.lines();
    if lines.next() != Some("---") {
        return 0;
    }
    let start = text.find('\n').map_or(text.len(), |i| i + 1);
    let mut end = start;
    for line in text[start..].split_inclusive('\n') {
        if line.trim_end_matches(['\r', '\n']) == "---" {
            return pseudocode::Style::of_front_matter(&text[start..end]).code();
        }
        end += line.len();
    }
    0 // Not closed: no front matter.
}

/// The text of a diagram file as one block (see `RenderOptions::diagram`).
fn diagram_file(text: &str, language: u8) -> Parse {
    let starts = md::line_starts(text);
    let line = |i: usize| &text[starts[i]..starts.get(i + 1).copied().unwrap_or(text.len())];
    let blank = |i: &usize| line(*i).trim_matches(['\u{feff}', ' ', '\t', '\r', '\n']).is_empty();
    let first = (0..starts.len()).find(|i| !blank(i));
    let last = (0..starts.len()).rev().find(|i| !blank(i));
    let (mut blocks, mut meta) = (Vec::new(), Vec::new());
    if let (Some(first), Some(last)) = (first, last) {
        let end = starts.get(last + 1).copied().unwrap_or(text.len());
        blocks.push(Block {
            kind: BlockKind::Code,
            lang: if language == 1 { "mermaid" } else { "dot" }.to_string(),
            text: strip_newline(&text[starts[first]..end]).trim_start_matches('\u{feff}').to_string(),
            ..hidden_block(first, last)
        });
        meta.push(Meta {
            slugs: Vec::new(),
            tasks: Some(Vec::new()),
        });
    }
    Parse {
        references: ReferenceTrace::default(),
        headings: Vec::new(),
        blocks,
        meta,
        front_matter_end: None,
    }
}

/// Whether a block is an algorithm: a top-level fenced `pseudocode` block
/// (see `pseudocode`). It stays a code block (`lang` and `text`), with the typeset algorithm in
/// `html` and `inline_math`; `html` is empty when it cannot be typeset (see
/// `pseudocode_error`).
pub(crate) fn is_algorithm(block: &Block) -> bool {
    block.kind == BlockKind::Code && pseudocode::is_pseudocode(&block.lang)
}

/// Typesets an algorithm block from its text as "Algorithm `number`".
pub(crate) fn typeset_algorithm(
    block: &mut Block,
    number: usize,
    math: bool,
    style: pseudocode::Style,
) {
    // The text starts below the fence. Without one the block is its text; a
    // fence makes it longer by a line at least.
    let newlines = block.text.bytes().filter(|&c| c == b'\n').count();
    let fenced = newlines < block.last_line - block.first_line;
    match pseudocode::render(&block.text, number, math, fenced as usize, style) {
        Ok(algorithm) => {
            block.html = algorithm.html;
            block.inline_math = algorithm.math;
        }
        Err(_) => {
            block.html.clear();
            block.inline_math.clear();
        }
    }
}

fn hidden_block(first_line: usize, last_line: usize) -> Block {
    Block {
        kind: BlockKind::Hidden,
        first_line,
        last_line,
        html: String::new(),
        lang: String::new(),
        text: String::new(),
        inline_math: Vec::new(),
        has_remote_image: false,
        has_picture: false,
        note: 0,
        details: 0,
        closes: 0,
        starts_open: false,
        rest: String::new(),
    }
}

/// See `Block::has_picture`.
fn has_picture(html: &str) -> bool {
    html.match_indices('<').any(|(at, _)| {
        let tag = html.as_bytes().get(at + 1..at + 4);
        tag.is_some_and(|tag| tag.eq_ignore_ascii_case(b"img"))
    })
}

/// The start of the HTML of a note box, see `Block::note`.
const NOTE_START: &str = "<blockquote class=\"note\">";

/// Whether a quote is one of GitHub's alerts, as GitHub's own renderer takes
/// them: the first line of its first paragraph is `[!NOTE]` (any case) and
/// nothing else, and something is shown after it. The kind (see
/// `Block::note`), and how many of the paragraph's children that line is.
fn note_of<'a>(quote: &'a AstNode<'a>) -> Option<(u8, usize)> {
    if !matches!(quote.data().value, NodeValue::BlockQuote) {
        return None;
    }
    let paragraph = quote.first_child()?;
    if !matches!(paragraph.data().value, NodeValue::Paragraph) {
        return None;
    }
    let mut line = String::new();
    let mut taken = 0;
    for child in paragraph.children() {
        taken += 1;
        match &child.data().value {
            NodeValue::Text(t) => line.push_str(t),
            NodeValue::SoftBreak | NodeValue::LineBreak => break,
            _ => return None,
        }
    }
    let kind = match line.trim().to_ascii_lowercase().as_str() {
        "[!note]" => 1,
        "[!tip]" => 2,
        "[!important]" => 3,
        "[!warning]" => 4,
        "[!caution]" => 5,
        _ => return None,
    };
    let comment = |html: &str| html.trim_start().starts_with("<!--") && html.trim_end().ends_with("-->");
    let shows = |node: &'a AstNode<'a>| match &node.data().value {
        NodeValue::HtmlInline(h) => !comment(h),
        NodeValue::HtmlBlock(h) => !comment(&h.literal),
        NodeValue::SoftBreak | NodeValue::LineBreak => false,
        _ => true,
    };
    (paragraph.children().skip(taken).any(shows) || quote.children().skip(1).any(shows)).then_some((kind, taken))
}

/// Stable sort by first line. Only footnote definitions (moved to the end by
/// comrak) and link definitions (appended) are out of place, so most
/// documents are checked and returned as they are; otherwise the large
/// blocks are not moved around by the sort, only (line, index) keys.
fn sort_by_line(blocks: Vec<(Block, Meta)>) -> Vec<(Block, Meta)> {
    if blocks.is_sorted_by_key(|b| b.0.first_line) {
        return blocks;
    }
    // The index makes the keys unique, which gives the stable order.
    let mut keys: Vec<(usize, usize)> = blocks
        .iter()
        .enumerate()
        .map(|(i, b)| (b.0.first_line, i))
        .collect();
    keys.sort_unstable();
    let mut slots: Vec<Option<(Block, Meta)>> = blocks.into_iter().map(Some).collect();
    keys.into_iter()
        .filter_map(|(_, i)| slots[i].take())
        .collect()
}

fn strip_newline(text: &str) -> &str {
    text.strip_suffix('\n')
        .map_or(text, |t| t.strip_suffix('\r').unwrap_or(t))
}

/// The YAML between the `---` lines of a front matter node.
fn front_matter_body(raw: &str) -> String {
    let mut lines: Vec<&str> = raw.lines().collect();
    if !lines.is_empty() {
        lines.remove(0);
    }
    while lines.last().is_some_and(|l| l.trim().is_empty()) {
        lines.pop();
    }
    if lines.last().is_some_and(|l| l.trim_end() == "---") {
        lines.pop();
    }
    lines.join("\n")
}

/// TeX of a paragraph that consists of one multi-line `$$` display math.
fn display_math<'a>(node: &'a AstNode<'a>) -> Option<String> {
    if !matches!(node.data().value, NodeValue::Paragraph) {
        return None;
    }
    let sp = node.data().sourcepos;
    let child = node.first_child()?;
    if sp.start.line == sp.end.line || child.next_sibling().is_some() {
        return None;
    }
    match &child.data().value {
        NodeValue::Math(m) if m.display_math => Some(m.literal.trim_matches('\n').to_string()),
        _ => None,
    }
}

fn front_matter(block: &mut Block, value: &str, options: &RenderOptions) {
    block.text = value.to_string();
    match options.front_matter {
        0 => block.kind = BlockKind::Hidden,
        2 => {
            // Simple "key: value" lines become a table; anything nested is
            // shown as code instead.
            let mut rows = String::new();
            // The body starts on the line after the opening `---`.
            for (offset, line) in value
                .lines()
                .enumerate()
                .map(|(i, l)| (i + 1, l))
                .filter(|(_, l)| !l.trim().is_empty())
            {
                let Some((key, val)) = line.split_once(':') else {
                    block.kind = BlockKind::FrontMatter;
                    return;
                };
                if line.starts_with([' ', '\t', '-']) {
                    block.kind = BlockKind::FrontMatter;
                    return;
                }
                rows.push_str("<tr><th>");
                write_line_marker(&mut rows, offset);
                escape_into(&mut rows, key.trim());
                rows.push_str("</th><td>");
                escape_into(&mut rows, val.trim().trim_matches('"'));
                rows.push_str("</td></tr>");
            }
            block.kind = BlockKind::Html;
            block.html = format!(
                "<table class=\"frontmatter\" cellspacing=\"0\" cellpadding=\"4\">{rows}</table>"
            );
        }
        _ => block.kind = BlockKind::FrontMatter,
    }
}

/// An empty named anchor recording that the rendered text after it starts
/// source line `offset` (relative to the block's first line). The C++ side
/// reads these positions back from the laid-out document to keep the source
/// and preview scrolled to the same line. Empty anchors take no space, add no
/// text and have no href, so they are invisible and are not links. The colon
/// keeps them apart from heading slugs.
fn write_line_marker(out: &mut String, offset: usize) {
    let _ = write!(out, "<a name=\"vn-line:{offset}\"></a>");
}

/// HTML-escapes `text` onto the end of `out`.
fn escape_into(out: &mut String, text: &str) {
    for c in text.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            _ => out.push(c),
        }
    }
}

/// GitHub-style heading anchor.
pub fn slug(text: &str) -> String {
    text.trim()
        .to_lowercase()
        .chars()
        .filter_map(|c| {
            if c.is_alphanumeric() || c == '-' || c == '_' {
                Some(c)
            } else if c.is_whitespace() {
                Some('-')
            } else {
                None
            }
        })
        .collect()
}

/// Nodes nested deeper than this are rendered as their plain text instead of
/// recursing further. Rendering recurses once per level, and a stack overflow
/// across the C++ bridge aborts the program; blocks are rendered on the GUI
/// thread, which has a 1 MiB stack on Windows. Hand-written documents stay far
/// below this (lists, quotes and inline markup together rarely pass 20).
const MAX_DEPTH: usize = 100;

struct Html<'a> {
    options: &'a RenderOptions,
    /// Footnote name (lowercase) to its 1-based number.
    footnotes: &'a HashMap<String, usize>,
    out: String,
    inline_math: Vec<String>,
    slugs: HashMap<String, usize>,
    /// First source line of the block being rendered.
    base_line: usize,
    /// Nesting level of the node being rendered, see `MAX_DEPTH`.
    depth: usize,
    /// Byte ranges of raw HTML from the document in `out`.
    raw_html: Vec<std::ops::Range<usize>>,
    /// Added to the parsed source lines to get the document's (the
    /// incremental parser parses part of the document).
    line_offset: usize,
    /// Slugs of the headings in the block being rendered, see `Meta`.
    heading_slugs: Vec<String>,
    /// Offsets in `out` of the task line numbers, see `Meta`.
    tasks: Vec<usize>,
    /// Algorithms (pseudocode blocks) rendered so far, counting those before
    /// the part of the document being parsed: the next is one more.
    algorithms: usize,
    /// As the front matter has them look.
    algorithm_style: pseudocode::Style,
    /// Whether a Markdown image in the block being rendered uses http/https.
    has_remote_image: bool,
}

impl<'r> Html<'r> {
    fn new(
        options: &'r RenderOptions,
        footnotes: &'r HashMap<String, usize>,
        line_offset: usize,
        slugs: HashMap<String, usize>,
    ) -> Self {
        Html {
            options,
            footnotes,
            out: String::with_capacity(4096),
            inline_math: Vec::new(),
            slugs,
            base_line: 0,
            depth: 0,
            raw_html: Vec::new(),
            line_offset,
            heading_slugs: Vec::new(),
            tasks: Vec::new(),
            algorithms: 0,
            algorithm_style: pseudocode::Style::of_code(options.algorithm_style),
            has_remote_image: false,
        }
    }

    /// The blocks for a top-level node with its (parsed) line range: one, or
    /// the pieces of an HTML block with foldable sections (see `details`).
    fn blocks<'a>(
        &mut self,
        node: &'a AstNode<'a>,
        first_line: usize,
        last_line: usize,
        mut add: impl FnMut(Block, Meta),
    ) {
        if let NodeValue::HtmlBlock(h) = &node.data().value
            && !h.is_latex()
            && let Some(pieces) = details::split(&h.literal)
        {
            for piece in pieces {
                add(
                    self.details(&h.literal, &piece, first_line, last_line),
                    Meta {
                        slugs: Vec::new(),
                        tasks: Some(Vec::new()),
                    },
                );
            }
            return;
        }
        let (block, meta) = self.block(node, first_line, last_line);
        add(block, meta);
    }

    /// A piece of raw HTML around a foldable section.
    fn details(&self, literal: &str, piece: &details::Piece, first_line: usize, last_line: usize) -> Block {
        let first = self.line_offset + first_line;
        let last = self.line_offset + last_line;
        let mut block = Block {
            kind: BlockKind::Html,
            ..hidden_block((first + piece.first_line).min(last), (first + piece.last_line).min(last))
        };
        let clean = |range: &std::ops::Range<usize>| {
            let html = &literal[range.clone()];
            let (limited, remote) = qt_html::sanitize_with_remote(html, &[0..html.len()]);
            (limited.unwrap_or_else(|| html.to_string()), remote)
        };
        (block.html, block.has_remote_image) = clean(&piece.range);
        block.has_picture = has_picture(&block.html);
        match &piece.part {
            details::Part::Html => {}
            details::Part::Opens { open, summary, rest } | details::Part::Whole { open, summary, rest } => {
                block.details = if matches!(piece.part, details::Part::Whole { .. }) { 3 } else { 1 };
                block.starts_open = *open;
                block.text = clean(summary).0;
                block.rest = clean(rest).0;
            }
            details::Part::Closes { count, before } => {
                block.details = 2;
                block.closes = (*count).min(255) as u8;
                block.rest = clean(before).0;
            }
        }
        block
    }

    /// A note box: the quote without its `[!NOTE]` line (the first `taken`
    /// children of its first paragraph), which the app draws as a label.
    fn note<'a>(&mut self, quote: &'a AstNode<'a>, taken: usize) {
        self.out.push_str(NOTE_START);
        self.depth += 1;
        for (i, child) in quote.children().enumerate() {
            if i > 0 {
                self.node(child);
            } else if child.children().nth(taken).is_some() {
                self.out.push_str("<p>");
                self.marker_at(child.data().sourcepos.start.line);
                self.children_from(child, taken);
                self.out.push_str("</p>");
            }
        }
        self.depth -= 1;
        self.out.push_str("</blockquote>");
    }

    /// The block for a top-level node with its (parsed) line range.
    fn block<'a>(
        &mut self,
        node: &'a AstNode<'a>,
        first_line: usize,
        last_line: usize,
    ) -> (Block, Meta) {
        let mut block = Block {
            kind: BlockKind::Html,
            ..hidden_block(first_line + self.line_offset, last_line + self.line_offset)
        };
        let mut meta = Meta {
            slugs: Vec::new(),
            tasks: Some(Vec::new()),
        };
        let data = node.data();
        match &data.value {
            NodeValue::CodeBlock(code) => {
                block.kind = BlockKind::Code;
                block.lang = code
                    .info
                    .split_whitespace()
                    .next()
                    .unwrap_or_default()
                    .to_string();
                block.text = strip_newline(&code.literal).to_string();
                if pseudocode::is_pseudocode(&block.lang) {
                    self.algorithms += 1;
                    typeset_algorithm(
                    &mut block,
                    self.algorithms,
                    self.options.math,
                    self.algorithm_style,
                );
                }
            }
            NodeValue::FrontMatter(raw) => {
                self.algorithm_style = pseudocode::Style::of_front_matter(raw);
                front_matter(&mut block, &front_matter_body(raw), self.options)
            }
            _ => {
                if let Some(tex) = display_math(node) {
                    block.kind = BlockKind::Math;
                    block.text = tex;
                } else {
                    self.out.clear();
                    self.inline_math.clear();
                    self.heading_slugs.clear();
                    self.tasks.clear();
                    self.base_line = first_line;
                    self.raw_html.clear();
                    self.has_remote_image = false;
                    if let Some((kind, taken)) = note_of(node) {
                        block.note = kind;
                        self.note(node, taken);
                    } else {
                        self.node(node);
                    }
                    // Copy rather than move: the scratch buffer keeps its
                    // capacity for the next block, and the copy is exact.
                    // Without raw HTML, nesting is bounded by MAX_DEPTH.
                    let (limited, html_remote) = if self.raw_html.is_empty() {
                        (None, false)
                    } else {
                        qt_html::sanitize_with_remote(&self.out, &self.raw_html)
                    };
                    match limited {
                        Some(limited) => {
                            block.html = limited;
                            // Offsets into the HTML before escaping.
                            if !self.tasks.is_empty() {
                                meta.tasks = None;
                            }
                        }
                        None => {
                            block.html = self.out.clone();
                            meta.tasks = Some(std::mem::take(&mut self.tasks));
                        }
                    }
                    block.has_remote_image = self.has_remote_image || html_remote;
                    block.has_picture = has_picture(&block.html);
                    block.inline_math = std::mem::take(&mut self.inline_math);
                    meta.slugs = std::mem::take(&mut self.heading_slugs);
                }
            }
        }
        (block, meta)
    }

    /// Children, with runs of text merged so that the typographer sees whole
    /// sentences.
    fn children<'a>(&mut self, node: &'a AstNode<'a>) {
        self.children_from(node, 0);
    }

    fn children_from<'a>(&mut self, node: &'a AstNode<'a>, skipped: usize) {
        let mut text = String::new();
        for child in node.children().skip(skipped) {
            match &child.data().value {
                NodeValue::Text(t) => text.push_str(t),
                NodeValue::SoftBreak => text.push('\n'),
                _ => {
                    self.text(&std::mem::take(&mut text));
                    self.node(child);
                }
            }
        }
        self.text(&text);
    }

    /// Escaped text, with the typographer and soft-break settings applied in
    /// one pass: `---`, `--`, `...` and smart quotes, then `&<>"` and `\n`.
    fn text(&mut self, value: &str) {
        let typographer = self.options.typographer;
        let breaks = self.options.breaks;
        let mut previous: Option<char> = None;
        let mut rest = value;
        while let Some(c) = rest.chars().next() {
            if typographer {
                let replacement = if rest.starts_with("---") {
                    Some(("\u{2014}", 3))
                } else if rest.starts_with("--") {
                    Some(("\u{2013}", 2))
                } else if rest.starts_with("...") {
                    Some(("\u{2026}", 3))
                } else {
                    None
                };
                if let Some((text, len)) = replacement {
                    self.out.push_str(text);
                    rest = &rest[len..];
                    // Neither whitespace nor an opening bracket.
                    previous = Some('\u{2014}');
                    continue;
                }
            }
            rest = &rest[c.len_utf8()..];
            match c {
                '&' => self.out.push_str("&amp;"),
                '<' => self.out.push_str("&lt;"),
                '>' => self.out.push_str("&gt;"),
                '"' if typographer => {
                    let opening = previous.is_none_or(|p| p.is_whitespace() || "([{".contains(p));
                    self.out.push(if opening { '\u{201C}' } else { '\u{201D}' });
                }
                '\'' if typographer => {
                    let opening = previous.is_none_or(|p| p.is_whitespace() || "([{".contains(p));
                    self.out.push(if opening { '\u{2018}' } else { '\u{2019}' });
                }
                '"' => self.out.push_str("&quot;"),
                '\n' if breaks => self.out.push_str("<br />"),
                _ => self.out.push(c),
            }
            previous = Some(c);
        }
    }

    fn link_open(&mut self, url: &str, title: &str) {
        self.out.push_str("<a href=\"");
        escape_into(&mut self.out, document_url(url));
        self.out.push('"');
        if !title.is_empty() {
            self.out.push_str(" title=\"");
            escape_into(&mut self.out, title);
            self.out.push('"');
        }
        self.out.push('>');
    }

    fn wrap<'a>(&mut self, node: &'a AstNode<'a>, tag: &str) {
        let _ = write!(self.out, "<{tag}>");
        self.children(node);
        let _ = write!(self.out, "</{tag}>");
    }

    /// Marks where the node's first source line starts in the output; the
    /// block's own first line needs no marker.
    fn marker<'a>(&mut self, node: &'a AstNode<'a>) {
        self.marker_at(node.data().sourcepos.start.line.saturating_sub(1));
    }

    fn marker_at(&mut self, line: usize) {
        if line > self.base_line {
            write_line_marker(&mut self.out, line - self.base_line);
        }
    }

    fn footnote_number(&self, id: &str) -> usize {
        self.footnotes.get(id).copied().unwrap_or(0)
    }

    /// Every recursive step of the renderer goes through here.
    fn node<'a>(&mut self, node: &'a AstNode<'a>) {
        if self.depth >= MAX_DEPTH {
            // Too deep to render: keep the text, drop the markup (and any raw
            // HTML) below this level.
            let mut plain = String::new();
            md::plain_text(node, &mut plain);
            self.text(&plain);
            return;
        }
        self.depth += 1;
        self.render(node);
        self.depth -= 1;
    }

    fn render<'a>(&mut self, node: &'a AstNode<'a>) {
        let data = node.data();
        match &data.value {
            NodeValue::Paragraph => {
                if let Some(tex) = display_math(node) {
                    // Display math nested in a list or quote.
                    self.out.push_str("<p align=\"center\">");
                    self.marker(node);
                    let _ = write!(
                        self.out,
                        "<img src=\"vn-math-display:{}\" /></p>",
                        self.inline_math.len()
                    );
                    self.inline_math.push(tex);
                } else {
                    self.out.push_str("<p>");
                    self.marker(node);
                    self.children(node);
                    self.out.push_str("</p>");
                }
            }
            NodeValue::Heading(h) => {
                let mut plain = String::new();
                md::plain_text(node, &mut plain);
                let base = slug(&plain);
                self.heading_slugs.push(base.clone());
                let seen = match self.slugs.get_mut(&base) {
                    Some(count) => {
                        *count += 1;
                        *count - 1
                    }
                    None => {
                        self.slugs.insert(base.clone(), 1);
                        0
                    }
                };
                let _ = write!(self.out, "<h{}><a name=\"", h.level);
                escape_into(&mut self.out, &base);
                if seen > 0 {
                    let _ = write!(self.out, "-{seen}");
                }
                self.out.push_str("\"></a>");
                self.marker(node);
                self.children(node);
                let _ = write!(self.out, "</h{}>", h.level);
            }
            NodeValue::Text(t) => self.text(t),
            NodeValue::SoftBreak => self.text("\n"),
            NodeValue::LineBreak => self.out.push_str("<br />"),
            NodeValue::Emph => self.wrap(node, "em"),
            NodeValue::Strong => self.wrap(node, "strong"),
            NodeValue::Strikethrough => self.wrap(node, "s"),
            NodeValue::Code(c) => {
                self.out.push_str("<code>");
                escape_into(&mut self.out, &c.literal);
                self.out.push_str("</code>");
            }
            NodeValue::Math(m) => {
                let _ = write!(
                    self.out,
                    // The app aligns it to the baseline (placeInlineMath).
                    "<img src=\"vn-math:{}\" />",
                    self.inline_math.len()
                );
                self.inline_math
                    .push(m.literal.trim_matches('\n').to_string());
            }
            NodeValue::Link(l) => {
                self.link_open(&l.url, &l.title);
                self.children(node);
                self.out.push_str("</a>");
            }
            NodeValue::Image(i) => {
                let mut alt = String::new();
                md::plain_text(node, &mut alt);
                let url = document_url(&i.url);
                if is_remote_scheme(url) {
                    self.has_remote_image = true;
                }
                self.out.push_str("<img src=\"");
                escape_into(&mut self.out, url);
                self.out.push_str("\" alt=\"");
                escape_into(&mut self.out, &alt);
                self.out.push('"');
                if !i.title.is_empty() {
                    self.out.push_str(" title=\"");
                    escape_into(&mut self.out, &i.title);
                    self.out.push('"');
                }
                self.out.push_str(" />");
            }
            NodeValue::FootnoteReference(f) => {
                let id = f.name.to_lowercase();
                let n = self.footnote_number(&id);
                self.out.push_str("<sup><a href=\"#fn-");
                escape_into(&mut self.out, &slug(&id));
                self.out.push_str("\">");
                if n > 0 {
                    let _ = write!(self.out, "{n}");
                } else {
                    escape_into(&mut self.out, &id);
                }
                self.out.push_str("</a></sup>");
            }
            NodeValue::FootnoteDefinition(f) => {
                let id = f.name.to_lowercase();
                self.out.push_str("<div class=\"footnote\"><a name=\"fn-");
                escape_into(&mut self.out, &slug(&id));
                let n = self.footnote_number(&id);
                let _ = write!(self.out, "\"></a><sup>{n}</sup> ");
                // The first paragraph's text follows the number on the same
                // line; Qt would start a new block for a <p>.
                for (i, child) in node.children().enumerate() {
                    if i == 0 && matches!(child.data().value, NodeValue::Paragraph) {
                        self.children(child);
                    } else {
                        self.node(child);
                    }
                }
                self.out.push_str("</div>");
            }
            NodeValue::BlockQuote => self.wrap(node, "blockquote"),
            NodeValue::List(l) => {
                let tasks = node
                    .children()
                    .all(|i| matches!(i.data().value, NodeValue::TaskItem(_)));
                let style = if tasks {
                    " style=\"list-style-type: none\""
                } else {
                    ""
                };
                let ordered = l.list_type == comrak::nodes::ListType::Ordered;
                if ordered {
                    let _ = write!(self.out, "<ol start=\"{}\"{style}>", l.start);
                } else {
                    let _ = write!(self.out, "<ul{style}>");
                }
                for item in node.children() {
                    self.item(item, l.tight);
                }
                self.out.push_str(if ordered { "</ol>" } else { "</ul>" });
            }
            NodeValue::Item(_) | NodeValue::TaskItem(_) => self.item(node, false),
            NodeValue::CodeBlock(c) => {
                self.out.push_str("<pre>");
                self.marker(node);
                escape_into(&mut self.out, c.literal.trim_end_matches('\n'));
                self.out.push_str("</pre>");
            }
            NodeValue::HtmlBlock(h) => {
                let start = self.out.len();
                self.out.push_str(h.literal.trim_end_matches(['\n', '\r']));
                self.raw_html.push(start..self.out.len());
            }
            NodeValue::HtmlInline(h) => {
                let start = self.out.len();
                self.out.push_str(h);
                self.raw_html.push(start..self.out.len());
            }
            NodeValue::ThematicBreak => self.out.push_str("<hr />"),
            NodeValue::Table(t) => {
                self.out
                    .push_str("<table cellspacing=\"0\" cellpadding=\"5\">");
                for (r, row) in node.children().enumerate() {
                    self.out.push_str("<tr>");
                    for (c, cell) in row.children().enumerate() {
                        let tag = if r == 0 { "th" } else { "td" };
                        let align = match t.alignments.get(c) {
                            Some(TableAlignment::Left) => " align=\"left\"",
                            Some(TableAlignment::Right) => " align=\"right\"",
                            Some(TableAlignment::Center) => " align=\"center\"",
                            _ => "",
                        };
                        let _ = write!(self.out, "<{tag}{align}>");
                        // The header row also stands for the delimiter line
                        // below it, which is not rendered.
                        if c == 0 {
                            self.marker(row);
                        }
                        self.children(cell);
                        let _ = write!(self.out, "</{tag}>");
                    }
                    self.out.push_str("</tr>");
                }
                self.out.push_str("</table>");
            }
            NodeValue::FrontMatter(_) => {}
            _ => self.children(node),
        }
    }

    fn item<'a>(&mut self, node: &'a AstNode<'a>, tight: bool) {
        self.out.push_str("<li>");
        self.marker(node);
        if let NodeValue::TaskItem(task) = &node.data().value {
            let line = node.data().sourcepos.start.line.saturating_sub(1) + self.line_offset;
            self.out.push_str("<a class=\"task\" href=\"vn-task:");
            self.tasks.push(self.out.len());
            let _ = write!(
                self.out,
                "{line}\">{}</a> ",
                if task.symbol.is_some() {
                    "\u{2611}"
                } else {
                    "\u{2610}"
                }
            );
        }
        // Tight list items hold paragraphs; drop their <p> so items don't
        // get paragraph spacing.
        for child in node.children() {
            if tight && matches!(child.data().value, NodeValue::Paragraph) {
                self.children(child);
            } else {
                self.node(child);
            }
        }
        self.out.push_str("</li>");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn opts() -> RenderOptions {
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

    #[test]
    fn splits_blocks_with_lines() {
        let doc = "# Title\n\nPara *em*\nnext line\n\n```python\nx = 1\n```\n\n$$\na^2\n$$\n";
        let b = blocks(doc, &opts());
        let summary: Vec<_> = b
            .iter()
            .map(|b| (b.kind, b.first_line, b.last_line))
            .collect();
        assert_eq!(
            summary,
            vec![
                (BlockKind::Html, 0, 0),
                (BlockKind::Html, 2, 3),
                (BlockKind::Code, 5, 7),
                (BlockKind::Math, 9, 11)
            ]
        );
        assert!(
            b[0].html
                .starts_with("<h1><a name=\"title\"></a>Title</h1>")
        );
        assert_eq!(b[1].html, "<p>Para <em>em</em>\nnext line</p>");
        assert_eq!(b[2].lang, "python");
        assert_eq!(b[2].text, "x = 1");
        assert_eq!(b[3].text, "a^2");
    }

    /// As https://api.github.com/markdown rendered each of these (2026-12-28).
    #[test]
    fn note_boxes_are_those_of_github() {
        let note = |doc: &str| {
            let b = blocks(doc, &opts());
            assert_eq!(b.len(), 1, "{doc}");
            (b[0].note, b[0].html.clone())
        };
        let text = "<blockquote class=\"note\"><p><a name=\"vn-line:1\"></a>text</p></blockquote>";
        for (doc, kind) in [
            ("> [!NOTE]\n> text", 1),
            ("> [!note]\n> text", 1),
            ("> [!Tip]  \n> text", 2),
            ("> [!IMPORTANT]\ntext", 3),
            ("> [!WARNING]\\\n> text", 4),
            (">    [!CAUTION]\n> text", 5),
            ("> \\[!NOTE]\n> text", 1),
        ] {
            assert_eq!(note(doc), (kind, text.to_string()), "{doc}");
        }
        assert_eq!(note("> [!NOTE]\n>\n> text").1, text.replace("vn-line:1", "vn-line:2"));
        assert_eq!(note(">\n> [!NOTE]\n> text").1, text.replace("vn-line:1", "vn-line:2"));
        let list = note("> [!TIP]\n> - a\n> - b");
        assert!(list.0 == 2 && list.1.starts_with("<blockquote class=\"note\"><ul><li>"), "{}", list.1);
        assert!(note("> [!CAUTION]\n> ```\n> code\n> ```").1.contains("<pre>"));
        for doc in [
            "> [!NOTE] text\n> more",
            "> [!NOTE]",
            "> [!NOTE]\n>\n",
            "> [!NOTE]\n> <!-- x -->",
            "> [!FOO]\n> text",
            "> [! NOTE]\n> text",
            "> **[!NOTE]**\n> text",
            "> > [!NOTE]\n> > text",
            "- a\n\n  > [!NOTE]\n  > text",
            "[!NOTE]\ntext",
        ] {
            let (kind, html) = note(doc);
            assert!(kind == 0 && html.contains("NOTE]") | html.contains("[!FOO]"), "{doc}: {html}");
        }
    }

    #[test]
    fn foldable_sections_say_what_they_open_and_close() {
        let doc = "<details open>\n<summary>A <b>b</b></summary>\n\n- x\n\n</details>\n<details><summary>B</summary>\ntext\n</details>\n\n<details><summary>C</summary><i>c</i></details>\n";
        let b = blocks(doc, &opts());
        let seen: Vec<_> = b
            .iter()
            .map(|b| (b.first_line, b.last_line, b.details, b.starts_open, b.text.as_str(), b.rest.as_str()))
            .collect();
        assert_eq!(
            seen,
            [
                (0, 1, 1, true, "A <b>b</b>", ""),
                (3, 3, 0, false, "", ""),
                (5, 5, 2, false, "", ""),
                (6, 6, 1, false, "B", ""),
                (7, 7, 0, false, "", ""),
                (8, 8, 2, false, "", ""),
                (10, 10, 3, false, "C", "<i>c</i>"),
            ]
        );
        // To show as it is, when it has no partner.
        assert_eq!(b[0].html, "<details open>\n<summary>A <b>b</b></summary>");
        // The document's own links and pictures are checked in every piece.
        let b = blocks("<details><summary><a href=\"vn-task:3\">A</a></summary><img src=\"https://x.org/a.png\"></details>\n", &opts());
        assert_eq!(b[0].text, "<a href=\"#\">A</a>");
        assert!(b[0].has_remote_image && b[0].rest.contains("x.org"));
        // Not in a list, a quote or code.
        for doc in ["- <details><summary>A</summary>x</details>\n", "> <details><summary>A</summary>\n", "    <details>\n"] {
            assert!(blocks(doc, &opts()).iter().all(|b| b.details == 0), "{doc}");
        }
    }

    #[test]
    fn a_diagram_file_is_one_block() {
        let o = RenderOptions { diagram: 1, ..opts() };
        // Its own front matter, blank lines and what would be Markdown.
        let text = "\n---\ntitle: T\n---\nflowchart TD\n\n  A[\"# x\"] --> B\n\n";
        let b = blocks(text, &o);
        assert_eq!(b.len(), 1);
        assert_eq!((b[0].kind, b[0].lang.as_str()), (BlockKind::Code, "mermaid"));
        assert_eq!((b[0].first_line, b[0].last_line), (1, 6));
        assert_eq!(b[0].text, text.trim());
        let b = blocks("\u{feff}digraph { a -> b }\r\n", &RenderOptions { diagram: 2, ..opts() });
        assert_eq!((b[0].lang.as_str(), b[0].text.as_str()), ("dot", "digraph { a -> b }"));
        assert!(blocks("", &o).is_empty() && blocks(" \n\n", &o).is_empty());
        // An edit parses it whole.
        let before = incremental::Document::parse("graph TD\n\nA\n", &o);
        let after = incremental::reparse(&before, "graph TD\n\nAB\n", &o);
        assert_eq!(after.blocks().len(), 1);
        assert_eq!(after.blocks()[0].text, "graph TD\n\nAB");
    }

    #[test]
    fn front_matter_sets_the_look_of_algorithms() {
        let body = "```algorithm\n\\begin{algorithm}\n\\If{a}{b\\;}\n\\end{algorithm}\n```\n";
        let html = |package: &str| {
            let doc = format!("---\nheader-includes:\n  - {package}\n---\n\n{body}");
            blocks(&doc, &opts())[1].html.clone()
        };
        let title = |lines: u8| format!("<p style=\"-qt-user-state:0; -qt-block-indent:{lines}\">");
        let long = html("\\usepackage{amsmath}");
        assert!(long.contains(&title(0)) && long.contains("<b>end if</b>"), "{long}");
        let short = html("\\usepackage[ruled]{algorithm2e}");
        assert!(short.contains(&title(0)) && short.contains("<b>end</b>"), "{short}");
        let feet = html("\\usepackage[ruled, vlined]{algorithm2e}");
        assert!(feet.contains(&title(1)) && !feet.contains("end"), "{feet}");
        let none = html("\\usepackage[noline,longend]{algorithm2e}");
        assert!(none.contains(&title(2)) && none.contains("<b>end if</b>"), "{none}");
        // Handed to a part of the document, which has no front matter.
        let doc = format!("---\na: \\usepackage[vlined]{{algorithm2e}}\n---\n\n{body}");
        let part = RenderOptions { algorithm_style: algorithm_style(&doc), ..opts() };
        assert_eq!(blocks(body, &part)[0].html, blocks(&doc, &opts())[1].html);
        assert_eq!(algorithm_style(body), 0);
        assert_eq!(algorithm_style(&doc), algorithm_style(&doc.replace('\n', "\r\n")));
        assert_ne!(algorithm_style(&doc), 0);
        // Not front matter: never closed.
        assert_eq!(algorithm_style(&doc.replace("\n---\n", "\n")), 0);
        // One commented out.
        assert_eq!(html("% \\usepackage[vlined]{algorithm2e}"), long);
        // It holds after an edit below it, and through a large document.
        let doc = format!("---\na: \\usepackage[vlined]{{algorithm2e}}\n---\n\nText\n\nMore\n\n{body}");
        let edited = doc.replace("More\n", "More\n\n```algorithm\n\\If{c}{d\\;}\n```\n");
        let after = incremental::reparse(&incremental::Document::parse(&doc, &opts()), &edited, &opts());
        assert!(after.spliced() && *after.blocks() == blocks(&edited, &opts()));
        let large = doc.replace("Text\n", &"Text\n\n".repeat(300_000));
        assert!(*incremental::Document::parse_large(&large, &opts()).blocks() == blocks(&large, &opts()));
    }

    /// The document of https://tex.stackexchange.com/a/452565, for pandoc, with
    /// its algorithm in a code block.
    #[test]
    fn latex_algorithms_show_as_in_a_paper() {
        let doc = "---\nheader-includes:\n  - \\usepackage[ruled,vlined,linesnumbered]{algorithm2e}\n---\n# Algorithm 1\nJust a sample algorithmn\n```pseudo\n\\begin{algorithm}[H]\n\\DontPrintSemicolon\n\\SetAlgoLined\n\\KwResult{Write here the result}\n\\SetKwInOut{Input}{Input}\\SetKwInOut{Output}{Output}\n\\Input{Write here the input}\n\\Output{Write here the output}\n\\BlankLine\n\\While{While condition}{\n    instructions\\;\n    \\eIf{condition}{\n        instructions1\\;\n        instructions2\\;\n    }{\n        instructions3\\;\n    }\n}\n\\caption{While loop with If/Else condition}\n\\end{algorithm} \n```\n\nAfter\n";
        let b = blocks(doc, &opts());
        assert_eq!(b.len(), 5);
        assert!(is_algorithm(&b[3]));
        assert_eq!((b[3].first_line, b[3].last_line), (6, 26));
        let html = &b[3].html;
        assert!(html.contains("<b>Algorithm 1:</b> While loop with If/Else condition"), "{html}");
        for shown in ["Result:", "Write here the input", "<i>While condition</i>", "instructions3", "<b>end</b>"] {
            assert!(html.contains(shown), "{shown}: {html}");
        }
        for hidden in ["usepackage", "BlankLine", "SetAlgoLined", "\\", "[H]"] {
            assert!(!html.contains(hidden), "{hidden}: {html}");
        }
        assert!(b[4].html.contains("After"));
    }

    /// Straight in the text a LaTeX algorithm is what CommonMark makes of its
    /// lines, as in other editors (see `algorithms::bare` for what offers a
    /// code block).
    #[test]
    fn latex_algorithms_without_a_fence_are_plain_text() {
        for name in ["algorithm", "algorithm*", "algorithm2e", "algorithmic"] {
            let doc = format!("Text\n\\begin{{{name}}}\n\\STATE a\n\n# b\n\n- c *d*\n\\end{{{name}}}\n\n```algorithm\n\\STATE f\n```\n");
            let b = blocks(&doc, &opts());
            assert_eq!(b.len(), 4, "{doc}");
            assert!(b[..3].iter().all(|b| b.kind == BlockKind::Html && !is_algorithm(b)));
            assert_eq!((b[0].first_line, b[0].last_line), (0, 2));
            assert!(b[0].html.contains("Text") && b[0].html.contains(&format!("\\begin{{{name}}}")), "{}", b[0].html);
            assert!(b[1].html.contains("<h1") && b[2].html.contains("<em>d</em>"));
            // Not counted either.
            assert!(b[3].html.contains("<b>Algorithm 1</b>"));
            // The headings are the text's.
            assert_eq!(crate::headings(&doc).len(), 1);
        }
    }

    #[test]
    fn line_markers_of_algorithms_count_from_the_block() {
        let doc = "```pseudocode\n\\begin{algorithm}\n\\begin{algorithmic}\n\\STATE a\n\n# b\n\n- c *d*\n\\end{algorithmic}\n\n\\STATE e\n\\end{algorithm}\n```\n\n```algorithm\n\\STATE f\n```\n";
        let b = blocks(doc, &opts());
        assert_eq!(b.len(), 2);
        assert!(b[0].html.contains("*d*"));
        let marker = |line: usize| {
            let mut s = String::new();
            write_line_marker(&mut s, line);
            s
        };
        assert!(b[0].html.contains(&marker(3)) && b[0].html.contains(&marker(10)));
        assert!(b[1].html.contains(&marker(1)) && !b[1].html.contains(&marker(2)));
    }

    #[test]
    fn algorithms_are_numbered_code_blocks() {
        let doc = "```pseudocode\n\\caption{One}\n\\STATE $x$\n```\n\n```python\nx\n```\n\n```Algorithm extra\n\\STATE y\n```\n\n- ```pseudocode\n  \\STATE z\n  ```\n\n```pseudocode\n```\n\n```algorithm\n\\STATE w\n```\n";
        let b = blocks(doc, &opts());
        assert_eq!(b.len(), 6);
        // Still code (the source and its language), with the algorithm in html.
        assert_eq!(b[0].kind, BlockKind::Code);
        assert_eq!(b[0].lang, "pseudocode");
        assert_eq!(b[0].text, "\\caption{One}\n\\STATE $x$");
        assert!(b[0].html.contains("<b>Algorithm 1:</b> One"));
        assert_eq!(b[0].inline_math, vec!["x".to_string()]);
        assert!(is_algorithm(&b[0]));
        // Other code is left alone.
        assert!(b[1].html.is_empty() && !is_algorithm(&b[1]));
        // Numbered in order, whatever the case of the language.
        assert!(b[2].html.contains("<b>Algorithm 2</b>"));
        // In a list it is code, as Mermaid is: only top-level blocks are typeset.
        assert!(b[3].html.contains("<pre"));
        assert!(!b[3].html.contains("Algorithm"));
        // One that cannot be typeset has no html, and counts all the same.
        assert!(is_algorithm(&b[4]));
        assert!(b[4].html.is_empty());
        assert!(b[5].html.contains("<b>Algorithm 4</b>"));
        // With math off, dollars are text.
        let off = blocks("```pseudocode\n\\STATE $x$\n```\n", &RenderOptions { math: false, ..opts() });
        assert!(off[0].inline_math.is_empty());
        assert!(off[0].html.contains("$x$"));
    }

    #[test]
    fn only_generated_links_can_use_internal_schemes() {
        let doc = "- [x] $x$ <a href='vn-task:3'>one</a> <img SRC=\"Vn-MaTh:2\">\n\n\
                   <div><a HrEf=&#118;n-task:9>two</a><img src=' &#9;&#x56;N-data:4'>\
                   <a href=\"&Tab;vn-future:5\">three</a><a href='https://example.com/vn-task:3'>ok</a></div>";
        let b = blocks(doc, &opts());
        assert!(b[0].html.contains("href=\"vn-task:0\""));
        assert!(b[0].html.contains("src=\"vn-math:0\""));
        assert!(b[0].html.contains("<a href='#'>one</a> <img SRC=\"#\">"));
        assert!(b[1].html.contains("<a HrEf=#>two</a><img src='#'><a href=\"#\">three</a>"));
        assert!(b[1].html.contains("href='https://example.com/vn-task:3'"));

        let doc = "[x](vn-task:0) ![y](Vn-math:0) ![z](vn-data:0) <vn-task:2> [ref][r] ![img][r] \
                   [encoded](&#118;n-task:1) [external](https://example.org/a)\n\n[r]: VN-task:5";
        let b = blocks(doc, &opts());
        let html = &b[0].html;
        assert_eq!(html.matches("href=\"#\"").count(), 4, "{html}");
        assert_eq!(html.matches("src=\"#\"").count(), 3, "{html}");
        assert!(html.contains("href=\"https://example.org/a\""));
        assert_eq!(document_url(" \u{1f}Vn-math-display:2"), "#");
        // Files and folders named vn-… are ordinary relative links.
        for own in ["vn-notes.md", "vn-notes.md#part", "VN-dir/a:b.md", "vn-a?x=1:2", "vn-"] {
            assert_eq!(document_url(own), own);
        }
        assert_eq!(document_url("vn-ta\tsk:3"), "#");
        let b = blocks("[notes](vn-notes.md)\n", &opts());
        assert!(b[0].html.contains("href=\"vn-notes.md\""), "{}", b[0].html);

        let doc = r#"<table background='vn-data:1'><tr><td style="background-image:url('VN-figure:2')"><img source="vn-math:3"></td></tr></table>

<style>p {background: url(\76 n-data:1)}</style>

<p style="background:url(https://example.org/vn-logo.png)">ok</p>"#;
        let b = blocks(doc, &opts());
        assert!(b[0].html.contains("background='#'"));
        assert!(b[0].html.contains("style=\"#\""));
        assert!(b[0].html.contains("source=\"#\""));
        assert!(!b[1].html.contains("n-data:1"));
        assert!(b[2].html.contains("url(https://example.org/vn-logo.png)"));
    }

    #[test]
    fn references_tasks_and_inline_math() {
        let doc = "- [x] done [site][s]\n- [ ] todo $x^2$\n\n[s]: https://example.com \"Ex\"\n";
        let b = blocks(doc, &opts());
        assert_eq!(b.len(), 2);
        assert!(b[0].html.contains("list-style-type: none"));
        assert!(
            b[0].html
                .contains("<a class=\"task\" href=\"vn-task:0\">\u{2611}</a>")
        );
        assert!(
            b[0].html
                .contains("<a href=\"https://example.com\" title=\"Ex\">site</a>")
        );
        assert!(b[0].html.contains("vn-math:0"));
        assert_eq!(b[0].inline_math, vec!["x^2".to_string()]);
        assert_eq!(b[1].kind, BlockKind::Hidden);
    }

    #[test]
    fn front_matter_modes() {
        let doc = "---\ntitle: Notes\ntags: x\n---\n\nText\n";
        let mut o = opts();
        let b = blocks(doc, &o);
        assert_eq!(b[0].kind, BlockKind::Html);
        assert!(
            b[0].html
                .contains("<th><a name=\"vn-line:1\"></a>title</th><td>Notes</td>")
        );
        assert!(
            b[0].html
                .contains("<th><a name=\"vn-line:2\"></a>tags</th>")
        );
        assert_eq!((b[0].first_line, b[0].last_line), (0, 3));
        o.front_matter = 1;
        assert_eq!(blocks(doc, &o)[0].kind, BlockKind::FrontMatter);
        o.front_matter = 0;
        assert_eq!(blocks(doc, &o)[0].kind, BlockKind::Hidden);
    }

    #[test]
    fn options_change_output() {
        let mut o = opts();
        o.breaks = true;
        o.typographer = true;
        let b = blocks("\"Hi\" -- a\nb\n", &o);
        assert_eq!(b[0].html, "<p>\u{201C}Hi\u{201D} \u{2013} a<br />b</p>");
        o.linkify = false;
        assert!(!blocks("see www.example.com\n", &o)[0].html.contains("<a"));
        o.linkify = true;
        assert!(
            blocks("see www.example.com\n", &o)[0]
                .html
                .contains("<a href")
        );
    }

    #[test]
    fn table_alignment_and_escaping() {
        let b = blocks("| a | b |\n|:--|--:|\n| 1 < 2 | 2 |\n", &opts());
        assert!(b[0].html.contains("<th align=\"left\">a</th>"));
        assert!(
            b[0].html
                .contains("<td align=\"left\"><a name=\"vn-line:2\"></a>1 &lt; 2</td>")
        );
        assert!(b[0].html.contains("<td align=\"right\">2</td>"));
    }

    fn lines(doc: &str) -> Vec<(BlockKind, usize, usize)> {
        blocks(doc, &opts())
            .iter()
            .map(|b| (b.kind, b.first_line, b.last_line))
            .collect()
    }

    #[test]
    fn definitions_become_hidden_blocks() {
        let doc = "text\n\n[a]: x.md\n[b]: <y z.md>\n   \"multi\n   line\"\n[c]:\n  w.md 'T'\n\nafter [a]\n";
        assert_eq!(
            lines(doc),
            vec![
                (BlockKind::Html, 0, 0),
                (BlockKind::Hidden, 2, 2),
                (BlockKind::Hidden, 3, 5),
                (BlockKind::Hidden, 6, 7),
                (BlockKind::Html, 9, 9),
            ]
        );
        assert!(
            blocks(doc, &opts())[4]
                .html
                .contains("<a href=\"x.md\">a</a>")
        );
    }

    #[test]
    fn text_that_is_not_a_definition_stays_text() {
        let b = blocks("[a]: x.md trailing\n\npara\n[b]: y\n", &opts());
        assert!(b.iter().all(|b| b.kind == BlockKind::Html));
        assert_eq!(b.len(), 2);
    }

    #[test]
    fn footnotes_keep_source_order_and_numbers() {
        let doc = "One[^b] two[^a]\n\n[^a]: Note A\n\n[^b]: Note B\n\nLast\n";
        let b = blocks(doc, &opts());
        let kinds: Vec<_> = b.iter().map(|b| b.first_line).collect();
        assert_eq!(kinds, vec![0, 2, 4, 6]);
        assert!(b[0].html.contains("<sup><a href=\"#fn-b\">2</a></sup>"));
        assert!(
            b[1].html
                .starts_with("<div class=\"footnote\"><a name=\"fn-a\"></a><sup>1</sup> ")
        );
    }

    #[test]
    fn nested_display_math_and_tight_lists() {
        let b = blocks("- a\n- b\n\n> $$\n> x\n> $$\n", &opts());
        assert_eq!(
            b[0].html,
            "<ul><li>a</li><li><a name=\"vn-line:1\"></a>b</li></ul>"
        );
        assert!(b[1].html.contains("vn-math-display:0"));
        assert_eq!(b[1].inline_math, vec!["x".to_string()]);
    }

    fn markers(html: &str) -> Vec<usize> {
        html.split("<a name=\"vn-line:")
            .skip(1)
            .map(|s| s[..s.find('"').unwrap()].parse().unwrap())
            .collect()
    }

    #[test]
    fn line_markers_are_relative_to_the_block() {
        // Table: body rows, after the header (0) and delimiter (1) lines.
        let b = blocks("intro\n\n| h |\n|---|\n| r1 |\n| r2 |\n", &opts());
        assert_eq!(markers(&b[1].html), vec![2, 3]);
        assert!(
            b[1].html
                .starts_with("<table cellspacing=\"0\" cellpadding=\"5\"><tr><th>h</th>")
        );
        // Lists, nested items and paragraphs in a quote.
        let b = blocks("x\n\n- a\n  - b\n- c\n\n> p\n>\n> q\n", &opts());
        assert_eq!(markers(&b[1].html), vec![1, 2]);
        assert_eq!(markers(&b[2].html), vec![2]);
        // A one-line block has none.
        assert!(markers(&blocks("# T\n", &opts())[0].html).is_empty());
    }

    #[test]
    fn typographer_runs_and_quotes() {
        let mut o = opts();
        o.typographer = true;
        let b = blocks("a---b -- c.... (\"d\") 'e' f's ----- g\n", &o);
        assert_eq!(
            b[0].html,
            "<p>a\u{2014}b \u{2013} c\u{2026}. (\u{201C}d\u{201D}) \u{2018}e\u{2019} f\u{2019}s \u{2014}\u{2013} g</p>"
        );
        o.typographer = false;
        assert_eq!(
            blocks("\"q\" -- &\n", &o)[0].html,
            "<p>&quot;q&quot; -- &amp;</p>"
        );
    }

    #[test]
    fn duplicate_headings_get_suffixes() {
        let b = blocks("# A\n\n# A\n", &opts());
        assert!(b[1].html.contains("<a name=\"a-1\"></a>"));
    }

    #[test]
    fn front_matter_text_is_the_yaml_body() {
        let mut o = opts();
        o.front_matter = 1;
        let b = blocks("---\ntitle: x\n---\n\ntext\n", &o);
        assert_eq!(b[0].text, "title: x");
        assert_eq!((b[0].first_line, b[0].last_line), (0, 2));
    }

    #[test]
    fn crlf_line_ranges() {
        assert_eq!(
            lines("# a\r\n\r\n[x]: y\r\n\r\ntext\r\n"),
            vec![
                (BlockKind::Html, 0, 0),
                (BlockKind::Hidden, 2, 2),
                (BlockKind::Html, 4, 4)
            ]
        );
    }

    /// Runs `f` on a thread with the 1 MiB stack of the Windows main thread.
    pub(crate) fn on_small_stack<F: FnOnce() + Send + 'static>(f: F) {
        std::thread::Builder::new()
            .stack_size(1 << 20)
            .spawn(f)
            .unwrap()
            .join()
            .unwrap();
    }

    fn count(html: &str, needle: &str) -> usize {
        html.matches(needle).count()
    }

    #[test]
    fn deep_blockquotes_are_flattened() {
        on_small_stack(|| {
            let doc = format!("{}deep *text*\n", "> ".repeat(10_000));
            let b = blocks(&doc, &opts());
            assert_eq!(b.len(), 1);
            let html = &b[0].html;
            let quotes = count(html, "<blockquote>");
            assert!((50..=MAX_DEPTH).contains(&quotes), "{quotes}");
            assert_eq!(quotes, count(html, "</blockquote>"));
            assert!(html.contains("deep text"));
        });
    }

    #[test]
    fn deep_emphasis_and_links_are_flattened() {
        on_small_stack(|| {
            for (open, close) in [
                ("*", "*"),
                ("_", "_"),
                ("**", "**"),
                ("[", "](u)"),
                ("~~", "~~"),
            ] {
                let doc = format!("{}x{}\n", open.repeat(50_000), close.repeat(50_000));
                let b = blocks(&doc, &opts());
                assert!(b[0].html.len() < 2 * doc.len(), "{open}");
            }
            // Headings and image alt text take the plain text of their
            // inline content.
            let deep = format!("{}x{}", "*".repeat(50_000), "*".repeat(50_000));
            let b = blocks(&format!("# {deep}\n\n![{deep}](i.png)\n"), &opts());
            assert!(b[0].html.starts_with("<h1><a name=\"x\"></a>"));
            assert!(b[1].html.contains("alt=\"x\""));
        });
    }

    #[test]
    fn deep_lists_mixed_with_quotes_are_flattened() {
        on_small_stack(|| {
            // Each "- > " opens a list, an item and a quote.
            let doc = format!("{}x\n", "- > 1. ".repeat(5_000));
            let html = &blocks(&doc, &opts())[0].html;
            assert!(html.ends_with("</ul>"));
            assert!(html.contains('x'));
            // Indented nesting on separate lines, with footnotes and tables
            // at the bottom.
            let mut doc = String::new();
            for i in 0..3_000 {
                doc.push_str(&"  ".repeat(i % 50));
                doc.push_str(if i % 2 == 0 { "- " } else { "> " });
                doc.push_str("item[^n]\n");
            }
            doc.push_str("\n[^n]: note\n");
            assert!(!blocks(&doc, &opts()).is_empty());
        });
    }

    #[test]
    fn other_entry_points_survive_deep_input() {
        // The outline, formatter and link scanner walk the tree without
        // recursion (comrak's own walks are iterative too).
        on_small_stack(|| {
            let docs = [
                format!("{}# deep *heading*\n", "> ".repeat(10_000)),
                format!("# {}x{}\n", "*".repeat(50_000), "*".repeat(50_000)),
                format!("{}x{}\n", "[".repeat(50_000), "](u)".repeat(50_000)),
                format!("{}[a](b)\n", "- > ".repeat(5_000)),
            ];
            for doc in &docs {
                let _ = crate::outline(doc);
                let _ = crate::format_markdown(doc);
                let _ = crate::link_targets(doc);
            }
            assert_eq!(crate::outline(&docs[0])[0].text, "deep heading");
            assert_eq!(crate::outline(&docs[1])[0].text, "x");
        });
    }

    #[test]
    fn ordinary_nesting_is_not_flattened() {
        // A quote in a list in a quote, nested emphasis and a nested list.
        let b = blocks(
            "> - item\n>\n>   > quoted **bold *both*** and [a *link*](u)\n>\n>   - inner\n",
            &opts(),
        );
        assert_eq!(
            b[0].html,
            "<blockquote><ul><li><p>item</p><blockquote><p><a name=\"vn-line:2\"></a>quoted <strong>bold <em>both</em></strong> and <a href=\"u\">a <em>link</em></a></p></blockquote><ul><li><a name=\"vn-line:4\"></a>inner</li></ul></li></ul></blockquote>"
        );
        // Just within the limit, nothing is lost.
        let depth = MAX_DEPTH - 2;
        let html = &blocks(&format!("{}*x*\n", "> ".repeat(depth)), &opts())[0].html;
        assert_eq!(count(html, "<blockquote>"), depth);
        assert!(html.contains("<p><em>x</em></p>"));
    }

    fn nested_tables(depth: usize) -> String {
        format!(
            "{}x{}\n",
            "<table><tr><td>".repeat(depth),
            "</td></tr></table>".repeat(depth)
        )
    }

    #[test]
    fn deep_html_is_escaped() {
        use qt_html::{MAX_ELEMENT_DEPTH, MAX_TABLE_DEPTH};
        on_small_stack(|| {
            let start = crate::cpu_time::Instant::now();
            // An HTML block, and inline HTML with one node per tag: the
            // depth is followed across the whole block.
            for doc in [nested_tables(50), format!("x {}", nested_tables(50))] {
                let html = &blocks(&doc, &opts())[0].html;
                assert_eq!(count(html, "<table>"), MAX_TABLE_DEPTH, "{html}");
                assert_eq!(count(html, "&lt;table>"), 50 - MAX_TABLE_DEPTH);
                assert!(html.contains("x</td></tr></table>"));
            }
            // Tables that Qt opens by itself for cells outside a table.
            let html = &blocks(&"<td></tr>".repeat(50), &opts())[0].html;
            assert!(count(html, "&lt;td>") >= 50 - MAX_TABLE_DEPTH, "{html}");
            // Any element.
            let html = &blocks(&"<div>".repeat(5000), &opts())[0].html;
            assert_eq!(count(html, "<div>"), MAX_ELEMENT_DEPTH);
            assert!(start.elapsed() < std::time::Duration::from_secs(2));
        });
    }

    #[test]
    fn markdown_tables_count_towards_the_depth() {
        use qt_html::MAX_TABLE_DEPTH;
        // A Markdown table in raw HTML tables, all in one quote.
        let doc = |depth: usize| {
            format!(
                "> {}\n>\n> | a |\n> |---|\n> | b |\n",
                "<table><tr><td>".repeat(depth)
            )
        };
        let html = &blocks(&doc(MAX_TABLE_DEPTH - 1), &opts())[0].html;
        assert!(html.contains("<table cellspacing"), "{html}");
        let html = &blocks(&doc(MAX_TABLE_DEPTH), &opts())[0].html;
        assert!(html.contains("&lt;table cellspacing"), "{html}");
    }

    #[test]
    fn ordinary_html_is_unchanged() {
        let docs = [
            // A README header: centred logo, badges and a layout table.
            "<p align=\"center\">\n  <img src=\"logo.png\" width=\"120\" alt=\"Logo\">\n</p>\n\n<table>\n  <tr>\n    <td><img src=\"a.png\"></td>\n    <td>\n      <table><tr><td>inner <b>bold</b></td></tr></table>\n    </td>\n  </tr>\n</table>\n",
            // Three nested tables with attributes, comments and odd case.
            "<TABLE width=\"100%\"><tr><td><!-- <table> -->\n<table class='x'><tr><td>\n<table border=1><tr><th>a > b</th></tr></table>\n</td></tr></table>\n</td></tr></TABLE>\n",
            // Inline HTML in a paragraph and in a Markdown table.
            "Text <kbd>Ctrl</kbd> and <span title=\"<table>\">x</span>.\n\n| a <br> b | <table><tr><td>c</td></tr></table> |\n|---|---|\n",
            // HTML in lists and quotes, mixed with Markdown.
            "- <table><tr><td>\n\n  > quote <b>x</b>\n  >\n  > <table><tr><td>y</td></tr></table>\n\n  </td></tr></table>\n",
            // Stray closes and an unclosed table.
            "</table></table><table><tr><td>a\n",
        ];
        for doc in docs {
            for block in blocks(doc, &opts()) {
                assert!(!block.html.contains("&lt;"), "{}", block.html);
                assert!(qt_html::limit_nesting(&block.html).is_none());
            }
        }
    }

    #[test]
    fn records_picture_flag() {
        let has = |md: &str| blocks(md, &opts()).iter().any(|b| b.has_picture);
        assert!(has("![a](a.png)\n"));
        assert!(has("Text ![a](http://example.com/a.png)\n"));
        assert!(has("<p align=center><IMG SRC='a.png'></p>\n"));
        assert!(has("<details><summary>x</summary>\n\n<img src=a.png>\n\n</details>\n"));
        assert!(!has("Words about <b>img</b> and `<img src=\"a.png\">`.\n"));
        assert!(!has("```html\n<img src=\"a.png\">\n```\n"));
        assert!(!has("| a |\n|---|\n| b |\n"));
    }

    #[test]
    fn records_remote_image_flag() {
        let has = |md: &str| blocks(md, &opts()).iter().any(|b| b.has_remote_image);
        // Positive cases: Markdown images, raw HTML img src/source, background, style url().
        assert!(has("![a](http://example.com/a.png)\n"));
        assert!(has("![a](HTTPS://example.com/a.png)\n"));
        assert!(has("<img src=\"http://example.com/a.png\">\n"));
        assert!(has("<IMG SRC='&#104;ttp://example.com/a.png'>\n"));
        assert!(has("<img src=\"&#x68;ttp://example.com/a.png\">\n"));
        assert!(has("<img source=\"https://example.com/a.png\">\n"));
        assert!(has("<img src=\"&Tab;http://example.com/a.png\">\n"));
        assert!(has("<table background=\"http://example.com/bg.png\"><tr><td>x</td></tr></table>\n"));
        assert!(has("<table><tr><td bac\u{212A}ground=\"http://example.com/k.png\">x</td></tr></table>\n"));
        assert!(has("<p style=\"background-image: url('http://example.com/b.png')\">x</p>\n"));
        assert!(has("<p style=\"background: url(\\68 ttp://example.com/e.png)\">x</p>\n"));
        assert!(has("<div><\u{017F}tyle>p { background-image: url(http://example.com/s.png) }</\u{017F}tyle></div>\n"));
        assert!(has("<style>p { background: url('https://example.com/u.png') }"));
        // Negative cases: prose, code, local/data/ftp, links, data-src, comments, &colon;, internal.
        assert!(!has("<\u{017F}tyle>p { background-image: url(http://example.com/s.png) }</\u{017F}tyle><p>x</p>\n"));
        assert!(!has("This prose mentions <img, background, and style without loading anything.\n"));
        assert!(!has("Use `<img src=\"http://example.com/a.png\">` and `style=\"background:url(http://x)\"`.\n"));
        assert!(!has("```html\n<img src=\"http://example.com/a.png\">\n```\n"));
        assert!(!has("![local](images/a.png)\n"));
        assert!(!has("![data](data:image/png;base64,AAAA)\n"));
        assert!(!has("![ftp](ftp://example.com/a.png)\n"));
        assert!(!has("[link](https://example.com/page)\n"));
        assert!(!has("<p><a href=\"http://example.com/page\">link</a></p>\n"));
        assert!(!has("<p><img data-src=\"http://example.com/lazy.png\" src=\"local.png\"></p>\n"));
        assert!(!has("<p><img src=\"http&colon;//example.com/no.png\"></p>\n"));
        assert!(!has("<p style=\"color: red\">styled</p>\n"));
        assert!(!has("<!-- <img src=\"http://example.com/hidden.png\"> -->\n"));
        assert!(!has("<p>&lt;img src=\"http://example.com/escaped.png\"&gt;</p>\n"));
        assert!(!has("<p><img src=\"vn-data:1\"></p>\n"));
    }

    #[test]
    fn perf_two_megabyte_document() {
        let unit = "## Heading\n\nA paragraph with *emphasis*, a [link](https://example.com/page) and `code`.\n\n- first item\n- second item\n\n\n";
        let doc = unit.repeat(20_000);
        assert!(doc.len() > 1_900_000);
        let start = crate::cpu_time::Instant::now();
        let b = blocks(&doc, &opts());
        let elapsed = start.elapsed();
        println!(
            "blocks() on {} bytes: {elapsed:?} ({} blocks)",
            doc.len(),
            b.len()
        );
        assert_eq!(b.len(), 60_000);
        // A guard against quadratic blowups, not a benchmark: shared CI
        // runners took 3.3 s for a debug build that usually takes under 2 s.
        assert!(
            elapsed < std::time::Duration::from_secs(10),
            "took {elapsed:?}"
        );
    }
}
