//! Incremental parsing: splice the blocks around an edit and any references
//! affected by it into the previous block list.
//! The result is always exactly what `blocks()` returns for the new text;
//! whenever that cannot be guaranteed, the whole document is parsed.
//!
//! Why splicing is exact. CommonMark is parsed line by line: what a line
//! becomes depends only on the line and on the blocks still open before it.
//! Take a line L that starts a top-level block, with a blank line L-1 that
//! no block covers (block ranges are contiguous, so no block runs from
//! before L-1 into L). Every earlier block is closed while L is processed
//! and the blocks begun at L are children of the document, as in a fresh
//! parse. The blank line has closed paragraphs and block quotes, so nothing
//! can claim L lazily or as a setext underline or table header; L starts at
//! column 0 with no list marker or `>` (see `starts_cleanly`), so no list
//! item or indented code can continue onto it. Fenced code and HTML blocks
//! that would swallow L are ruled out by checking that a block starts at L.
//! Lines from L on are then parsed exactly as in a document that starts at
//! L, and the earlier blocks exactly as in a document that ends before L.
//!
//! The window is the unchanged lines [A, B) around the edit with such
//! boundaries: A is checked in the previous parse (the lines up to and
//! including A are unchanged, so the parse up to A is too); B is checked in
//! the previous parse and, for the new text, by parsing the window together
//! with line B and requiring that line to start a block (it also makes the
//! window's last blocks close the way they do in the whole document, not at
//! the end of the text).
//!
//! Link references use the whole document's first definition of each label.
//! When a winner changes, additional windows cover the affected lookups.
//! Fall back for footnotes, `\r` line ends, front matter the edit could change or
//! remove, and different options. Heading anchors count earlier headings
//! with the same slug: the window starts from the counts before it, and
//! blocks after it must not have a slug whose count the edit changed. Task
//! checkboxes carry their absolute line, which is moved with the block.
//! Algorithms are numbered through the document: the window numbers on from
//! the ones before it, and those after it are typeset again with their new
//! numbers when the window has more or fewer than before.

mod references;
use references::References;
use std::collections::HashMap;
use std::sync::{Arc, LazyLock};

use comrak::nodes::NodeValue;
use comrak::{Arena, ReferenceContext, ReferenceTrace, parse_document_with_references};

use super::pseudocode::Style;
use super::{Html, Meta, is_algorithm, parse, typeset_algorithm};
use crate::ffi::{Block, Heading, RenderOptions};
use crate::md;

/// Windows up to this size are always parsed incrementally; larger ones only
/// when they are under half the document (else a full parse costs about the
/// same).
const SMALL_WINDOW: usize = 64 * 1024;

/// Texts over twice this size are parsed in windows of about this many bytes,
/// one after the other (see `parse_windowed`): comrak keeps the tree of all
/// it parses until it is done, some 18 times the text (180 MB for 10 MB).
const PARSE_WINDOW: usize = 512 * 1024;

/// A parsed document, kept so that the next version of its text can be
/// parsed incrementally.
pub struct Document {
    text: String,
    starts: Vec<usize>,
    options: [u8; 7],
    blocks: Vec<Block>,
    /// Shared with the documents made from this one.
    meta: Vec<Arc<Meta>>,
    front_matter_end: Option<usize>,
    references: ReferenceTrace,
    headings: Vec<Heading>,
    has_outline: bool,
    /// No footnote definitions or carriage returns.
    local: bool,
    /// Made by splicing a window into the previous blocks.
    spliced: bool,
}

impl Document {
    pub fn parse(text: &str, options: &RenderOptions) -> Document {
        let parsed = parse(text, options);
        Document {
            text: text.to_owned(),
            starts: md::line_starts(text),
            options: options_key(options),
            blocks: parsed.blocks,
            meta: parsed.meta.into_iter().map(shared_meta).collect(),
            front_matter_end: parsed.front_matter_end,
            local: !text.contains('\r') && parsed.references.footnotes.is_empty(),
            references: parsed.references,
            headings: parsed.headings,
            has_outline: false,
            spliced: false,
        }
        .with_outline(options)
    }

    pub fn has_outline(&self) -> bool {
        self.has_outline
    }

    pub fn parsed_headings(&self) -> &Vec<Heading> {
        &self.headings
    }

    fn with_outline(mut self, options: &RenderOptions) -> Self {
        self.has_outline = self.outline_matches_source(options);
        self
    }

    /// Source always recognizes dollar math and leaves bare URLs alone.
    /// An automatic link keeps its URL in the title, while a destination
    /// written as [title](url) is irrelevant. Outside headings the options
    /// can matter through footnote order and the reference byte limit.
    fn outline_matches_source(&self, options: &RenderOptions) -> bool {
        let url = |s: &str| s.contains("://") || s.contains("www.");
        let math = !options.math && self.text.contains('$');
        let links = options.linkify && url(&self.text);
        if !math && !links {
            return true;
        }
        if !self.references.footnotes.is_empty()
            || (links && self.headings.iter().any(|h| url(&h.text)))
        {
            return false;
        }
        // Each lookup consumes a closing bracket. Even a different set of
        // lookups cannot hit the limit if this upper bound fits.
        let max_size = self
            .references
            .definitions
            .iter()
            .map(|(_, _, r)| r.url.len() + r.title.len())
            .max()
            .unwrap_or(0);
        let budget = (self.text.len() - self.front_matter_end.unwrap_or(0)).min(100_000);
        let limited = max_size != 0 && self.text.matches(']').count() > budget / max_size;
        if !math && !limited {
            return true;
        }
        let mut checked = 0;
        for (block, meta) in self.blocks.iter().zip(&self.meta) {
            if meta.slugs.is_empty() {
                continue;
            }
            let start = self.starts[block.first_line];
            let end = self
                .starts
                .get(block.last_line + 1)
                .copied()
                .unwrap_or(self.text.len());
            let source = &self.text[start..end];
            if (math && source.contains('$')) || (limited && source.contains('[')) {
                return false;
            }
            checked += meta.slugs.len();
        }
        // Very deep headings may be outside the renderer's recursion limit.
        checked == self.headings.len()
    }

    /// A document of the given blocks that the next version of its text is
    /// parsed from scratch for (not `local`): what is left when parsing
    /// panicked.
    pub fn unparsed(text: &str, blocks: Vec<Block>) -> Document {
        Document {
            text: text.to_owned(),
            starts: Vec::new(),
            options: [u8::MAX; 7],
            blocks,
            meta: Vec::new(),
            front_matter_end: None,
            references: ReferenceTrace::default(),
            headings: Vec::new(),
            has_outline: false,
            local: false,
            spliced: false,
        }
    }

    /// The same as `parse`, but a large text is parsed in windows (see
    /// `parse_windowed`), which needs far less memory on the way.
    pub fn parse_large(text: &str, options: &RenderOptions) -> Document {
        if text.len() > 2 * PARSE_WINDOW && options.diagram == 0 {
            if let Some(document) = parse_windowed(text, options, PARSE_WINDOW) {
                return document;
            }
        }
        Document::parse(text, options)
    }

    pub fn blocks(&self) -> &Vec<Block> {
        &self.blocks
    }

    /// Whether the blocks were spliced rather than parsed from scratch.
    pub fn spliced(&self) -> bool {
        self.spliced
    }
}

/// The blocks of `text`, a new version of `previous`'s text.
pub fn reparse(previous: &Document, text: &str, options: &RenderOptions) -> Document {
    splice(previous, text, options).unwrap_or_else(|| Document::parse_large(text, options))
}

/// The meta in an `Arc`, one shared by all for the many blocks without
/// headings or task boxes (each would take some 80 bytes).
fn shared_meta(meta: Meta) -> Arc<Meta> {
    static NONE: LazyLock<Arc<Meta>> = LazyLock::new(|| {
        Arc::new(Meta {
            slugs: Vec::new(),
            tasks: Some(Vec::new()),
        })
    });
    if meta == **NONE {
        Arc::clone(&NONE)
    } else {
        Arc::new(meta)
    }
}

fn options_key(o: &RenderOptions) -> [u8; 7] {
    [
        o.breaks as u8,
        o.linkify as u8,
        o.typographer as u8,
        o.math as u8,
        o.front_matter,
        o.diagram,
        o.algorithm_style,
    ]
}

/// Whether the text could start with front matter (comrak skips a BOM).
fn may_have_front_matter(text: &str) -> bool {
    text.starts_with('\u{feff}') || text.starts_with("---")
}

fn common_prefix(a: &[u8], b: &[u8]) -> usize {
    const CHUNK: usize = 4096;
    let n = a.len().min(b.len());
    let mut i = 0;
    while i + CHUNK <= n && a[i..i + CHUNK] == b[i..i + CHUNK] {
        i += CHUNK;
    }
    while i < n && a[i] == b[i] {
        i += 1;
    }
    i
}

/// Length of the common suffix, at most `max`.
fn common_suffix(a: &[u8], b: &[u8], max: usize) -> usize {
    const CHUNK: usize = 4096;
    let mut i = 0;
    while i + CHUNK <= max
        && a[a.len() - i - CHUNK..a.len() - i] == b[b.len() - i - CHUNK..b.len() - i]
    {
        i += CHUNK;
    }
    while i < max && a[a.len() - 1 - i] == b[b.len() - 1 - i] {
        i += 1;
    }
    i
}

/// The line starts of the new text, from those of the old: the same up to
/// line `lo0`, found again in the changed lines, moved after line `lo1`.
fn new_line_starts(
    old_starts: &[usize],
    old_len: usize,
    new: &[u8],
    lo0: usize,
    lo1: usize,
) -> Vec<usize> {
    let moved = |start: usize| (start + new.len()) - old_len;
    let tail = &old_starts[lo1 + 1..];
    // The line break before the first moved line is in the common suffix.
    let scan_end = tail.first().map_or(new.len(), |&start| moved(start) - 1);
    let mut starts = Vec::with_capacity(old_starts.len() + 16);
    starts.extend_from_slice(&old_starts[..=lo0]);
    let from = old_starts[lo0];
    for (i, &c) in new[from..scan_end].iter().enumerate() {
        if c == b'\n' {
            starts.push(from + i + 1);
        }
    }
    starts.extend(tail.iter().map(|&start| moved(start)));
    starts
}

/// Index of the line holding byte `offset`.
fn line_of(starts: &[usize], offset: usize) -> usize {
    starts.partition_point(|&s| s <= offset) - 1
}

fn line_bytes<'t>(text: &'t [u8], starts: &[usize], line: usize) -> &'t [u8] {
    let end = starts.get(line + 1).copied().unwrap_or(text.len());
    &text[starts[line]..end]
}

fn is_blank(text: &[u8], starts: &[usize], line: usize) -> bool {
    line_bytes(text, starts, line)
        .iter()
        .all(|&c| matches!(c, b' ' | b'\t' | b'\n'))
}

/// Whether a block that starts on this line, after a blank line, cannot
/// continue anything open before it: no indentation, list marker, block
/// quote marker or setext underline (see the module comment).
fn starts_cleanly(text: &[u8], starts: &[usize], line: usize) -> bool {
    match line_bytes(text, starts, line).first() {
        Some(&c) => {
            c.is_ascii_alphabetic()
                || c >= 0x80
                || matches!(
                    c,
                    b'#' | b'`'
                        | b'~'
                        | b'<'
                        | b'|'
                        | b'$'
                        | b'!'
                        | b'['
                        | b'\\'
                        | b'('
                        | b'"'
                        | b'\''
                        | b'&'
                )
        }
        None => false,
    }
}

/// Whether line `line` of the previous text can bound a window: a block
/// starts there, and the line before is blank and in no block.
fn is_boundary(prev: &Document, index: usize, line: usize) -> bool {
    let text = prev.text.as_bytes();
    line > 0
        && prev.blocks[index].kind != crate::ffi::BlockKind::Hidden
        && is_blank(text, &prev.starts, line - 1)
        && (index == 0 || prev.blocks[index - 1].last_line + 1 < line)
        && starts_cleanly(text, &prev.starts, line)
}

/// The block (and meta) moved down by `delta` lines; `None` if a task
/// checkbox's line cannot be moved.
fn shifted(block: &Block, meta: &Arc<Meta>, delta: isize) -> Option<(Block, Arc<Meta>)> {
    let mut b = block.clone();
    b.first_line = block.first_line.checked_add_signed(delta)?;
    b.last_line = block.last_line.checked_add_signed(delta)?;
    let mut m = Arc::clone(meta);
    if delta != 0 {
        let tasks = meta.tasks.as_ref()?;
        if !tasks.is_empty() {
            let html = block.html.as_bytes();
            let mut out = String::with_capacity(block.html.len() + tasks.len());
            let mut new_tasks = Vec::with_capacity(tasks.len());
            let mut last = 0;
            for &at in tasks {
                let digits = html[at..].iter().take_while(|c| c.is_ascii_digit()).count();
                let line: usize = block.html[at..at + digits].parse().ok()?;
                out.push_str(&block.html[last..at]);
                new_tasks.push(out.len());
                out.push_str(&line.checked_add_signed(delta)?.to_string());
                last = at + digits;
            }
            out.push_str(&block.html[last..]);
            b.html = out;
            m = Arc::new(Meta {
                slugs: meta.slugs.clone(),
                tasks: Some(new_tasks),
            });
        }
    }
    Some((b, m))
}

/// Where comrak's front matter ends in a text without `\r` (see
/// `split_off_front_matter` in comrak): at the first `---` line after the
/// opening one, and a blank line after it, however far down; or the whole
/// text when its last line is the first `---`.
fn front_matter_extent(text: &str) -> Option<usize> {
    let bom = text.len() - text.strip_prefix('\u{feff}').unwrap_or(text).len();
    let s = &text[bom..];
    let rest = s.strip_prefix("---\n")?;
    if let Some(n) = rest.find("\n---\n") {
        let end = 4 + n + 5;
        return Some(bom + end + s[end..].starts_with('\n') as usize);
    }
    rest.find("\n---")
        .filter(|&n| 4 + n + 4 == s.len())
        .map(|_| text.len())
}

/// Why a window could not be parsed.
enum WindowError {
    /// Its end does not bound it (a block runs on past it): try a later one.
    End,
    /// The text has something that reaches across windows: parse it whole.
    Whole,
}

struct Window<'a> {
    nodes: Vec<(&'a comrak::nodes::AstNode<'a>, usize, usize)>,
    offset: usize,
    front_matter_end: Option<usize>,
    trace: ReferenceTrace,
}

/// The top-level nodes of the window of `text` from line `a` up to line `b`
/// (or the end), with their parsed line ranges and the offset that makes
/// those document lines; checked as `splice` checks its window: a block
/// starts at `a` and at `b`, and none runs from before `b` into it.
fn parse_window<'a>(
    arena: &'a Arena<'a>,
    text: &str,
    starts: &[usize],
    a: usize,
    b: Option<usize>,
    options: &comrak::Options,
    context: Option<ReferenceContext>,
) -> Result<Window<'a>, WindowError> {
    let mut trace = ReferenceTrace::default();
    let tail = b.map_or(text.len(), |b| {
        starts.get(b + 1).copied().unwrap_or(text.len())
    });
    // After a blank line unless the window starts the text, as in splice().
    let (root, offset) = if a == 0 {
        (
            parse_document_with_references(arena, &text[..tail], options, context, &mut trace),
            0,
        )
    } else {
        let source = format!("\n{}", &text[starts[a]..tail]);
        (
            parse_document_with_references(arena, &source, options, context, &mut trace),
            a - 1,
        )
    };
    if !trace.footnotes.is_empty() {
        return Err(WindowError::Whole);
    }
    let b_parsed = b.map(|b| b - offset);
    let mut nodes = Vec::new();
    let mut front_matter_end = None;
    let mut found_b = b_parsed.is_none();
    for node in root.children() {
        match &node.data().value {
            NodeValue::FootnoteDefinition(_) => return Err(WindowError::Whole),
            NodeValue::FrontMatter(raw) => {
                if a > 0 {
                    return Err(WindowError::Whole);
                }
                // As parse(): comrak skips one BOM before looking for it.
                let bom = text.len() - text.strip_prefix('\u{feff}').unwrap_or(text).len();
                front_matter_end = Some(bom + raw.len());
            }
            _ => {}
        }
        let (f, l) = md::line_range(node);
        if nodes.is_empty() && a > 0 && f != 1 {
            return Err(WindowError::Whole);
        }
        if let Some(b) = b_parsed {
            if f >= b {
                found_b = f == b;
                break;
            }
            if l + 1 >= b {
                return Err(WindowError::End);
            }
        }
        nodes.push((node, f, l));
    }
    if !found_b {
        return Err(WindowError::End);
    }
    // Omit the lookahead and return document lines, as for the blocks.
    trace.definitions.retain_mut(|d| {
        d.0 += offset;
        b.is_none_or(|end| d.0 < end)
    });
    trace.lookups.retain_mut(|u| {
        u.0 += offset;
        b.is_none_or(|end| u.0 < end)
    });
    Ok(Window {
        nodes,
        offset,
        front_matter_end,
        trace,
    })
}

/// The blocks of `text` parsed window after window, each of about `window`
/// bytes or more, so that comrak never holds the tree of the whole text. Each
/// window ends where the next can start: before a line that bounds a window
/// as `splice` requires (a blank line before it, which no block covers, and a
/// clean start), checked by parsing the window together with that line. The
/// heading anchors carry on from window to window. Exactly `parse`'s result;
/// `None` for a text with definitions, footnotes or `\r`,
/// which reach across the whole text.
fn parse_windowed(text: &str, options: &RenderOptions, window: usize) -> Option<Document> {
    if text.contains('\r') || text.contains("]:") {
        return None;
    }
    let mut references = ReferenceTrace::default();
    let mut headings = Vec::new();
    let bytes = text.as_bytes();
    let starts = md::line_starts(text);
    let comrak_options = md::options(options.math, options.linkify);
    let no_footnotes = HashMap::new();
    let mut counts: HashMap<String, usize> = HashMap::new();
    let mut algorithms = 0;
    let mut algorithm_style = Style::of_code(options.algorithm_style);
    let mut blocks = Vec::new();
    let mut meta: Vec<Arc<Meta>> = Vec::new();
    let mut front_matter_end = None;
    // The line that bounds a window: the first after byte `from` that can.
    let boundary_after = |from: usize, a: usize| {
        if from >= text.len() {
            return None;
        }
        (line_of(&starts, from).max(a + 1)..starts.len()).find(|&line| {
            is_blank(bytes, &starts, line - 1) && starts_cleanly(bytes, &starts, line)
        })
    };
    // The first window takes in all of the front matter (it may reach far).
    let front_matter = if may_have_front_matter(text) {
        front_matter_extent(text)
    } else {
        None
    };
    let mut a = 0;
    loop {
        let mut span = window;
        let least = if a == 0 { front_matter.unwrap_or(0) } else { 0 };
        let mut b = boundary_after((starts[a] + span).max(least), a);
        let arena = Arena::new();
        let Window {
            nodes,
            offset,
            front_matter_end: front,
            trace,
        } = loop {
            match parse_window(&arena, text, &starts, a, b, &comrak_options, None) {
                Ok(parsed) => break parsed,
                Err(WindowError::Whole) => return None,
                // A block runs on past b (a fence, a comment, an HTML block
                // that blank lines don't end): twice as far, so that a long
                // one costs a few parses, not one a boundary.
                Err(WindowError::End) => {
                    span *= 2;
                    b = boundary_after((starts[a] + span).max(least), a);
                }
            }
        };
        references.lookups.extend(trace.lookups);
        if a == 0 {
            // (Found by comrak in the window as in the whole text.)
            if front != front_matter {
                return None;
            }
            front_matter_end = front;
        }
        let mut renderer = Html::new(options, &no_footnotes, offset, std::mem::take(&mut counts));
        renderer.algorithms = algorithms;
        renderer.algorithm_style = algorithm_style;
        for &(node, f, l) in &nodes {
            extend_headings(&mut headings, node, offset);
            renderer.blocks(node, f, l, |block, block_meta| {
                blocks.push(block);
                meta.push(shared_meta(block_meta));
            });
        }
        counts = std::mem::take(&mut renderer.slugs);
        algorithms = renderer.algorithms;
        algorithm_style = renderer.algorithm_style;
        match b {
            Some(next) => a = next,
            None => break,
        }
    }
    blocks.shrink_to_fit();
    meta.shrink_to_fit();
    Some(
        Document {
            text: text.to_owned(),
            starts,
            options: options_key(options),
            blocks,
            meta,
            front_matter_end,
            references,
            headings,
            has_outline: false,
            local: true,
            spliced: false,
        }
        .with_outline(options),
    )
}

fn splice(prev: &Document, text: &str, options: &RenderOptions) -> Option<Document> {
    if options_key(options) != prev.options
        || options.diagram != 0
        || !prev.local
        || text.contains('\r')
    {
        return None;
    }
    let old = prev.text.as_bytes();
    let new = text.as_bytes();
    // Source ranges let us partition dependencies without inspecting
    // untouched paragraphs. Unusual source positions must not skip a use.
    if !prev.references.lookups.is_sorted_by_key(|u| u.0)
        || !prev.references.definitions.is_sorted_by_key(|d| d.0)
    {
        return None;
    }
    if old == new {
        return Some(Document {
            text: prev.text.clone(),
            starts: prev.starts.clone(),
            blocks: prev.blocks.clone(),
            meta: prev.meta.clone(),
            references: prev.references.clone(),
            headings: prev.headings.clone(),
            spliced: true,
            ..*prev
        });
    }
    let p = common_prefix(old, new);
    let s = common_suffix(old, new, old.len().min(new.len()) - p);

    // Front matter: comrak finds it from the start of the text. Without `\r`
    // it is the same as before when the edit begins after it and the byte
    // that follows it (which decides whether a blank line belongs to it).
    let front_matter = may_have_front_matter(&prev.text) || may_have_front_matter(text);
    if front_matter && !prev.front_matter_end.is_some_and(|end| p > end) {
        return None;
    }

    // Old lines [0, lo0) and new lines [0, lo0) are the same, as are old
    // lines after lo1 and new lines after lo1 + delta.
    let lo0 = line_of(&prev.starts, p);
    let lo1 = line_of(&prev.starts, old.len() - s);
    let starts = new_line_starts(&prev.starts, old.len(), new, lo0, lo1);
    let delta = starts.len() as isize - prev.starts.len() as isize;
    debug_assert_eq!(
        line_of(&starts, new.len() - s) as isize - lo1 as isize,
        delta
    );

    // Window start: line `a`, the first line of block `first` (or the start
    // of the text), before the first changed line.
    let blocks = &prev.blocks;
    let mut first = blocks.partition_point(|b| b.first_line < lo0);
    let a = loop {
        if first == 0 {
            if front_matter {
                return None;
            }
            break 0;
        }
        first -= 1;
        let line = blocks[first].first_line;
        if is_boundary(prev, first, line) {
            break line;
        }
    };
    // Window end: line `b`, the first line of block `end`, after the last
    // changed line and the blank line after it; or the end of the text.
    let mut end = blocks.partition_point(|b| b.first_line < lo1 + 2);
    while end < blocks.len() && !is_boundary(prev, end, blocks[end].first_line) {
        end += 1;
    }
    let b_new = (end < blocks.len())
        .then(|| blocks[end].first_line.checked_add_signed(delta))
        .flatten();
    if end < blocks.len() && b_new.is_none() {
        return None;
    }

    let window_start = starts[a];
    let window_end = b_new.map_or(new.len(), |b| starts[b]);
    let size = window_end - window_start;
    if size > SMALL_WINDOW && 2 * size > new.len() {
        return None;
    }

    let comrak_options = md::options(options.math, options.linkify);
    let b = blocks
        .get(end)
        .map_or(prev.starts.len(), |block| block.first_line);
    let mut refs = References::update(
        prev,
        text,
        &starts,
        a..b,
        a..b_new.unwrap_or(starts.len()),
        &comrak_options,
    )?;
    let edit = first..end;
    let windows = refs.windows(prev, edit.clone())?;

    let mut result = Document {
        text: text.to_owned(),
        starts,
        options: prev.options,
        blocks: Vec::with_capacity(blocks.len()),
        meta: Vec::with_capacity(blocks.len()),
        front_matter_end: prev.front_matter_end,
        references: ReferenceTrace::default(),
        headings: Vec::with_capacity(prev.headings.len()),
        has_outline: false,
        local: true,
        spliced: true,
    };
    let mut algorithms = 0;
    // (The front matter is the same as before.)
    let algorithm_style = prev.front_matter_end.map_or(Style::of_code(options.algorithm_style), |end| {
        Style::of_front_matter(&prev.text[..end])
    });
    let mut old_algorithms = 0;
    let mut counts = HashMap::new();
    let mut changed = HashMap::<String, isize>::new();
    let mut cursor = 0;
    let mut shift = 0;
    let mut lookups = prev.references.lookups.as_slice();
    let mut headings = prev.headings.as_slice();
    let mut parsed_bytes = 0;

    // One pass in source order, copying the gaps between windows. Carry
    // heading, algorithm and reference counts through both kinds of region.
    for range in windows.into_iter().map(Some).chain([None]) {
        let start = range.as_ref().map_or(blocks.len(), |r| r.start);
        if start < cursor {
            return None;
        }
        let from = if range.as_ref() == Some(&edit) {
            a
        } else if start == 0 && range.is_some() {
            0
        } else {
            blocks
                .get(start)
                .map_or(prev.starts.len(), |block| block.first_line)
        };
        // Heading lines are one-based, block lines zero-based.
        let keep = headings.partition_point(|h| h.line <= from);
        for mut h in headings[..keep].iter().cloned() {
            h.line = h.line.checked_add_signed(shift)?;
            result.headings.push(h);
        }
        headings = &headings[keep..];
        let n = lookups.partition_point(|u| u.0 < from);
        refs.append(&lookups[..n], shift)?;
        lookups = &lookups[n..];
        for i in cursor..start {
            let (mut block, meta) = shifted(&blocks[i], &prev.meta[i], shift)?;
            for slug in &meta.slugs {
                if changed.get(slug).is_some_and(|&n| n != 0) {
                    return None;
                }
                *counts.entry(slug.clone()).or_default() += 1;
            }
            if is_algorithm(&block) {
                algorithms += 1;
                old_algorithms += 1;
                if algorithms != old_algorithms {
                    typeset_algorithm(&mut block, algorithms, options.math, algorithm_style);
                }
            }
            result.blocks.push(block);
            result.meta.push(meta);
        }
        let Some(range) = range else { break };
        let left = from.checked_add_signed(shift)?;
        if range == edit {
            shift = delta;
        }
        let to = blocks
            .get(range.end)
            .map_or(prev.starts.len(), |block| block.first_line);
        let right = to.checked_add_signed(shift)?;
        let limit = result.starts.get(right).copied().unwrap_or(text.len());
        parsed_bytes += limit.checked_sub(result.starts[left])?;
        if parsed_bytes > SMALL_WINDOW && 2 * parsed_bytes > text.len() {
            return None;
        }
        let arena = Arena::new();
        let boundary = (right < result.starts.len()).then_some(right);
        let Window {
            nodes,
            offset,
            front_matter_end: front,
            trace,
        } = parse_window(
            &arena,
            text,
            &result.starts,
            left,
            boundary,
            &comrak_options,
            Some(refs.context()),
        )
        .ok()?;
        if front.is_some() {
            return None;
        }
        headings = &headings[headings.partition_point(|h| h.line <= to)..];
        for &(node, _, _) in &nodes {
            extend_headings(&mut result.headings, node, offset);
        }
        let skipped = lookups.partition_point(|u| u.0 < to);
        lookups = &lookups[skipped..];
        refs.append(&trace.lookups, 0)?;
        // The boundary line used as lookahead must not have changed the
        // definitions seen in the initial block parse.
        if !trace.definitions.iter().eq(refs
            .trace
            .definitions
            .iter()
            .filter(|d| left <= d.0 && d.0 < right))
        {
            return None;
        }
        for i in range.clone() {
            for slug in &prev.meta[i].slugs {
                *changed.entry(slug.clone()).or_default() -= 1;
            }
            old_algorithms += is_algorithm(&blocks[i]) as usize;
        }
        let no_footnotes = HashMap::new();
        let mut renderer = Html::new(options, &no_footnotes, offset, counts);
        renderer.algorithms = algorithms;
        renderer.algorithm_style = algorithm_style;
        let mut window = Vec::with_capacity(nodes.len());
        for (node, f, l) in nodes {
            renderer.blocks(node, f, l, |block, meta| window.push((block, meta)));
        }
        // Match the whole renderer, including uncovered definition lines
        // that are represented as editable hidden blocks.
        let source = &text[result.starts[left]..limit];
        if source.contains("]:") {
            let lines = md::line_starts(source);
            let mut covered = vec![false; lines.len()];
            for (block, _) in &window {
                covered
                    .get_mut(block.first_line - left..=block.last_line - left)?
                    .fill(true);
            }
            for def in crate::links::definitions(source, &lines, &covered) {
                window.push((
                    super::hidden_block(left + def.first_line, left + def.last_line),
                    Meta {
                        tasks: Some(Vec::new()),
                        ..Meta::default()
                    },
                ));
            }
            window = super::sort_by_line(window);
        }
        for (block, meta) in window {
            for slug in &meta.slugs {
                *changed.entry(slug.clone()).or_default() += 1;
            }
            result.blocks.push(block);
            result.meta.push(shared_meta(meta));
        }
        counts = renderer.slugs;
        algorithms = renderer.algorithms;
        cursor = range.end;
    }
    result.references = refs.trace;
    Some(result.with_outline(options))
}

fn extend_headings<'a>(
    out: &mut Vec<Heading>,
    node: &'a comrak::nodes::AstNode<'a>,
    offset: usize,
) {
    for mut heading in node.descendants().filter_map(crate::heading) {
        heading.line += offset;
        out.push(heading);
    }
}

#[cfg(test)]
mod tests;
