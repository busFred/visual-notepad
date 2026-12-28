//! Rust side of Visual Notepad: Markdown parsing and rendering (comrak)
//! and Mermaid and Graphviz diagrams. Exposed to C++ through the cxx bridge below.

mod algorithms;
#[cfg(test)]
mod cpu_time;
mod details;
mod format;
mod graphviz;
mod gzip;
mod html_table;
mod hyphenation;
mod links;
mod mathml;
mod md;
mod mermaid;
mod merman_svg;
mod pack;
mod pictures;
mod render;
mod table;
mod text_width;

use comrak::nodes::{AstNode, NodeValue};
use comrak::{Arena, parse_document};

#[cxx::bridge(namespace = "vn::core")]
mod ffi {
    /// One heading in the document outline.
    #[derive(Clone, Debug, PartialEq)]
    struct Heading {
        /// 1 to 6.
        level: u8,
        /// Plain text of the heading, inline markup stripped.
        text: String,
        /// 1-based source line of the heading's first character.
        line: usize,
    }

    /// How a top-level block is shown in the visual editor.
    #[derive(Debug)]
    enum BlockKind {
        /// Rendered from `html`.
        Html,
        /// Fenced or indented code; `lang` and `text`.
        Code,
        /// Display math; TeX in `text`.
        Math,
        /// Front matter shown as code; source in `text`.
        FrontMatter,
        /// Not shown (link definitions, hidden front matter).
        Hidden,
    }

    /// One top-level block with its 0-based source line range.
    #[derive(Clone, Debug, PartialEq)]
    struct Block {
        kind: BlockKind,
        first_line: usize,
        last_line: usize,
        /// For Html blocks, and the typeset algorithm of a Code block whose
        /// lang is `pseudocode` or `algorithm` (empty if it cannot be
        /// typeset: see pseudocode_error). Inline math appears as
        /// <img src="vn-math:N"> (and display math nested in lists as
        /// "vn-math-display:N").
        html: String,
        lang: String,
        text: String,
        /// TeX for each vn-math image, by index.
        inline_math: Vec<String>,
        /// True if this block can make Qt request an http/https picture
        /// (Markdown image, raw HTML img src/source, background attribute,
        /// or CSS url() in a style attribute or element).
        has_remote_image: bool,
        /// True if there is an <img> tag in the `html` of an Html block (a
        /// formula too): any picture, wherever its file is.
        has_picture: bool,
        /// A quote GitHub shows as a note box: 1 note, 2 tip, 3 important,
        /// 4 warning, 5 caution. Its `html` starts with
        /// `<blockquote class="note">` and is without the `[!NOTE]` line.
        note: u8,
        /// Raw HTML of a foldable section (`<details>` with a `<summary>`):
        /// 1 opens one, 2 closes `closes` of them, 3 is all of one; else 0.
        /// Whether the tags have partners is not known here (see
        /// folding::detailsSections): `html` is all of the block, to show
        /// when they have none. Of 1 and 3, `text` is what is in the summary,
        /// `starts_open` whether the section has the `open` attribute, and
        /// `rest` the HTML after the summary; of 2, `rest` is what is before
        /// the closing tag.
        details: u8,
        closes: u8,
        starts_open: bool,
        rest: String,
    }

    /// Markdown rendering settings from Preferences.
    struct RenderOptions {
        breaks: bool,
        linkify: bool,
        typographer: bool,
        math: bool,
        /// 0 = hide, 1 = code block, 2 = table.
        front_matter: u8,
        /// The text is a diagram file, not Markdown: 1 = Mermaid,
        /// 2 = Graphviz. All of it (but the blank lines around it) is one
        /// Code block with `mermaid` or `dot` as its lang.
        diagram: u8,
        /// How algorithms look where the text has no front matter to say so:
        /// 0, or what `algorithm_style` gave for the text it is a part of.
        algorithm_style: u8,
    }

    /// A Mermaid diagram as shapes, to be drawn at any size without losing
    /// sharpness. Coordinates are the diagram's own units (pixels at 100 %),
    /// its text already turned into outlines (with the fonts it was laid out
    /// with). Shapes are drawn in order, each over the ones before.
    struct DiagramDrawing {
        width: f32,
        height: f32,
        /// The size of its text, in its units (pixels at 100 %); 0 if not
        /// known. The app keeps a wide diagram from shrinking past the
        /// point where its text would be too small to read.
        font_size: f32,
        /// The outlines of all shapes, one after another: 0 move to, 1 line
        /// to, 2 quadratic curve to, 3 cubic curve to, 4 close.
        verbs: Vec<u8>,
        /// Their points as x, y: one for a move or a line, two for a
        /// quadratic curve, three for a cubic one.
        points: Vec<f32>,
        shapes: Vec<DiagramShape>,
        gradients: Vec<DiagramGradient>,
        pictures: Vec<DiagramPicture>,
        clips: Vec<DiagramClip>,
    }

    struct DiagramShape {
        /// 0 fills its outline, 1 strokes it, 2 draws `picture`.
        kind: u8,
        /// Where its verbs and points end (they start where the previous
        /// shape's end); in floats for the points.
        verbs_end: u32,
        points_end: u32,
        /// From the shape's coordinates to the diagram's, as SVG's
        /// matrix(a b c d e f).
        transform: [f32; 6],
        /// 0xAARRGGBB (not premultiplied), with the fill or stroke opacity in
        /// the alpha; used when `gradient` is -1.
        color: u32,
        /// Index in `gradients`, or -1.
        gradient: i32,
        /// Of the groups around the shape, multiplied.
        opacity: f32,
        /// How it mixes with what is under it (CSS mix-blend-mode): 0
        /// normal, 1 multiply, 2 screen, 3 overlay, 4 darken, 5 lighten, 6
        /// color-dodge, 7 color-burn, 8 hard-light, 9 soft-light, 10
        /// difference, 11 exclusion, 12 hue, 13 saturation, 14 color, 15
        /// luminosity.
        blend: u8,
        even_odd: bool,
        /// Of a stroke: its width, 0 butt / 1 round / 2 square caps, 0 miter
        /// / 1 round / 2 bevel joins, the miter limit, and dashes and their
        /// offset (none: solid), in the shape's units.
        width: f32,
        cap: u8,
        join: u8,
        miter_limit: f32,
        dashes: Vec<f32>,
        dash_offset: f32,
        /// Index in `pictures`, or -1.
        picture: i32,
        /// Index in `clips` of the clip it is drawn inside, or -1.
        clip: i32,
    }

    /// A rectangle the shapes it applies to are drawn inside (SVG's
    /// clip-path, as merman writes it: one rectangle), and inside its
    /// `parent`'s too.
    struct DiagramClip {
        /// x, y, width and height, in its own coordinates.
        rect: [f32; 4],
        /// From its coordinates to the diagram's, as SVG's matrix(a b c d e f).
        transform: [f32; 6],
        /// Index in `clips` (always a lower one), or -1.
        parent: i32,
    }

    struct DiagramGradient {
        radial: bool,
        /// Linear: x1, y1, x2, y2 (and two unused); radial: cx, cy, r, fx,
        /// fy, fr. In the shape's units, after `transform`.
        geometry: [f32; 6],
        transform: [f32; 6],
        /// 0 pad, 1 reflect, 2 repeat.
        spread: u8,
        offsets: Vec<f32>,
        /// 0xAARRGGBB with the stop's and the paint's opacity in the alpha.
        colors: Vec<u32>,
    }

    /// A picture carried in the diagram (data:), drawn over (0, 0) to
    /// (width, height) of its shape's coordinates.
    struct DiagramPicture {
        /// PNG, JPEG, GIF or WebP.
        data: Vec<u8>,
        width: f32,
        height: f32,
    }

    /// A LaTeX algorithm without a code fence (see `bare_algorithms`).
    struct BareAlgorithm {
        /// 0-based lines of its `\begin{...}` and its `\end{...}`.
        first_line: usize,
        last_line: usize,
        /// How many backticks a fence around it needs.
        fence: usize,
    }

    /// What tex_to_mathml made of a formula.
    struct MathMl {
        /// Empty if it cannot be written, for the reason `error` gives.
        markup: String,
        error: String,
    }

    /// What `pack_unpack` found in a TextPack.
    struct Unpacked {
        /// The folder in the ZIP its files are in: "" or "Name.textbundle/".
        root: String,
        /// The name of its text ("text.md").
        text: String,
        /// The files unpacked in assets/, by their names there.
        assets: Vec<String>,
        /// Entries that are not used, kept as they are.
        kept: usize,
        /// Of them, those in assets/: under names (or as links) that are not safe.
        unsafe_names: usize,
    }

    /// A file for a TextPack: "info.json", "text.md", "assets/a.png", ...
    struct PackPart {
        name: String,
        /// Where its contents are read from; empty: `bytes`.
        file: String,
        bytes: Vec<u8>,
    }

    /// A link, image or definition destination in the source text.
    struct LinkTarget {
        /// UTF-16 offset of the destination's first character.
        start: usize,
        /// UTF-16 offset just past the destination's last character.
        end: usize,
        /// The destination as written (percent-encoding intact).
        dest: String,
    }

    /// A picture in the source text, as the parser reads it (not in code,
    /// in an HTML comment or in another tag's attribute).
    struct PictureSpan {
        /// UTF-16 offsets of the whole picture: `![...](...)`, a reference
        /// (`![...][label]`, `![label][]`, `![label]`) or an `<img ...>` tag.
        start: usize,
        end: usize,
        /// Of its description: between `![` and `]`; of an `<img>` tag, its
        /// whole alt attribute (`alt="..."`, or `alt` with no value; none:
        /// both just after `<img`).
        alt_start: usize,
        alt_end: usize,
        /// An `<img>` tag.
        html: bool,
        /// Its address as the renderer takes it: a Markdown picture's
        /// destination (a reference's from its definition), an `<img>`'s src
        /// as written (without quotes; entities not decoded).
        dest: String,
    }

    /// A document whose pictures have other addresses (`repoint_pictures`).
    struct Repointed {
        text: String,
        /// The pictures that could not be given theirs, by their number.
        failed: Vec<usize>,
    }

    /// The first `<img>` tag shown in some HTML: its src and alt values as
    /// written (without quotes; entities not decoded).
    struct HtmlImage {
        found: bool,
        src: String,
        alt: String,
    }

    /// What can be done to a table (see `table_edit`).
    #[derive(Debug, PartialEq)]
    enum TableOp {
        RowAbove,
        RowBelow,
        ColumnLeft,
        ColumnRight,
        DeleteRow,
        DeleteColumn,
        DeleteTable,
        RowUp,
        RowDown,
        ColumnBefore,
        ColumnAfter,
        AlignNone,
        AlignLeft,
        AlignCenter,
        AlignRight,
        SortAscending,
        SortDescending,
        Transpose,
        Realign,
        /// Replaces the text of one cell with the `arg` given.
        SetCell,
        ToHtml,
        ToPipe,
    }

    /// The table around a position. Rows count from the header (0); the
    /// delimiter line is part of the header.
    struct TableInfo {
        found: bool,
        /// 0-based lines, the last one included.
        first_line: usize,
        last_line: usize,
        /// Including the header.
        rows: usize,
        cols: usize,
        /// The row and column of the position.
        row: usize,
        col: usize,
        /// Of that column: 0 none, 1 left, 2 center, 3 right.
        alignment: u8,
        /// Whether the text is what `Realign` would make of it.
        aligned: bool,
        /// Whether this is an HTML table.
        html: bool,
        /// Bit `1 << TableOp.repr` for accepted operations (except aligned Realign).
        available: u32,
    }

    /// Lines to put in place of `first_line..=last_line`.
    struct TableEdit {
        ok: bool,
        changed: bool,
        /// The lines go and nothing replaces them (`replacement` is empty).
        remove: bool,
        first_line: usize,
        last_line: usize,
        replacement: String,
        /// Where the caret goes, in the lines after the edit.
        caret_line: usize,
        caret_column: usize,
        /// Lines at the start and at the end of the old lines that are the
        /// same in `replacement`: only the ones between need replacing.
        keep_before: usize,
        keep_after: usize,
    }

    /// The text of one cell, possibly spanning multiple lines.
    struct TableCell {
        found: bool,
        line: usize,
        /// UTF-16 columns on `line` and `end_line`.
        start: usize,
        end_line: usize,
        end: usize,
        text: String,
    }

    extern "Rust" {
        /// The table that holds 0-based `line` of `text`, and which cell
        /// `column` (UTF-16 units into the line) is in.
        fn table_info(text: &str, line: usize, column: usize) -> TableInfo;
        /// The table holding `line` after `op` on the cell at (`row`, `col`).
        fn table_edit(text: &str, line: usize, op: TableOp, row: usize, col: usize, arg: &str) -> TableEdit;
        /// `table_edit` for the `rows` x `cols` cells starting at (`row`,
        /// `col`): see `table::edit_range`.
        #[allow(clippy::too_many_arguments)]
        fn table_edit_range(
            text: &str,
            line: usize,
            op: TableOp,
            row: usize,
            col: usize,
            rows: usize,
            cols: usize,
            arg: &str,
        ) -> TableEdit;
        /// Where cell (`row`, `col`) of the table holding `line` is.
        fn table_cell(text: &str, line: usize, row: usize, col: usize) -> TableCell;
        fn outline(markdown: &str) -> Vec<Heading>;
        fn blocks(markdown: &str, options: &RenderOptions) -> Vec<Block>;
        /// A document's blocks together with what it takes to parse the
        /// next version of its text incrementally.
        type Document;
        /// The same blocks as `blocks`.
        fn parse(markdown: &str, options: &RenderOptions) -> Box<Document>;
        /// The blocks of `markdown`, a new version of `previous`'s text:
        /// exactly those of `parse(markdown, options)`, made by parsing only
        /// the blocks around the edits when that is safe.
        fn reparse(previous: &Document, markdown: &str, options: &RenderOptions) -> Box<Document>;
        fn blocks(self: &Document) -> &Vec<Block>;
        fn has_outline(self: &Document) -> bool;
        fn parsed_headings(self: &Document) -> &Vec<Heading>;
        /// Whether `reparse` parsed only the blocks around the edits.
        fn spliced(self: &Document) -> bool;
        /// A Mermaid diagram as shapes; throws with the parse error, or
        /// "diagram too large". `font_size` is the text size in the
        /// diagram's units (pixels at 100 %); 0 is the theme's own. The
        /// diagram's own `%%{init: …}%%` line overrides it. `on_paper`: for
        /// printing, where a diagram's own dark theme is drawn light.
        /// `cancel`: calls the render off from another thread; it then
        /// throws "cancelled" soon (merman's layout stops at its next check).
        fn mermaid_drawing(
            code: &str,
            theme: &str,
            font_size: f32,
            on_paper: bool,
            cancel: &RenderCancel,
        ) -> Result<DiagramDrawing>;
        /// A way to call a diagram render off (see `mermaid_drawing`),
        /// shared by the thread that renders and the one that may cancel.
        type RenderCancel;
        fn new_render_cancel() -> Box<RenderCancel>;
        fn cancel(self: &RenderCancel);
        fn is_cancelled(self: &RenderCancel) -> bool;
        /// Whether the render, done, was refused as "diagram too large" at
        /// its deadline: perhaps only because the machine was busy, where
        /// a refusal by size would come again.
        fn out_of_time(self: &RenderCancel) -> bool;
        /// For tests: how long a diagram may take from now on
        /// (milliseconds; 0 for the usual 1.5 s).
        fn set_diagram_time_limit_ms(ms: u32);
        /// A Graphviz (DOT) diagram as shapes, its text `font_size` pixels
        /// high at 100 % (0: automatic); throws with the parse error, or
        /// "diagram too large". `cancel`: as for `mermaid_drawing` (not
        /// started if already called off; its layout is not interrupted).
        fn graphviz_drawing(code: &str, font_size: f32, cancel: &RenderCancel) -> Result<DiagramDrawing>;
        /// Which library lays Mermaid diagrams out from now on: "legacy"
        /// for mermaid-rs-renderer (the fallback, for a release), anything
        /// else for merman (the default).
        fn set_mermaid_renderer(name: &str);
        /// GitHub-style anchor for a heading's text.
        fn heading_slug(text: &str) -> String;
        /// The LaTeX algorithms written straight in the text, in order: closed
        /// and not inside a list, a quote or other code.
        fn bare_algorithms(markdown: &str) -> Vec<BareAlgorithm>;
        /// Why the algorithm `code` (the text of a fenced `pseudocode`,
        /// `pseudo` or `algorithm` block) cannot be typeset, for a block whose `html`
        /// the parser left empty; empty if it can.
        fn pseudocode_error(code: &str) -> String;
        /// How the front matter of `markdown` has its algorithms look (see
        /// `RenderOptions::algorithm_style`).
        fn algorithm_style(markdown: &str) -> u8;
        /// Canonical CommonMark form of a document (GFM, front matter, math).
        fn format_markdown(markdown: &str) -> String;
        /// Rewrites relative destinations so that a text copied from a
        /// document in `from_dir` keeps pointing at the same files when pasted
        /// into a document in `to_dir`.
        fn rebase_links(text: &str, from_dir: &str, to_dir: &str) -> String;
        /// Destinations of inline links, images and definitions, in order.
        fn link_targets(markdown: &str) -> Vec<LinkTarget>;
        /// The pictures of a document, in order.
        fn picture_spans(markdown: &str, options: &RenderOptions) -> Vec<PictureSpan>;
        /// The document with other addresses for its pictures: `to[i]` for
        /// the i-th of `picture_spans` (empty: as it is). The new ones are
        /// percent-encoded: no spaces, quotes, brackets or `&`.
        fn repoint_pictures(markdown: &str, options: &RenderOptions, to: &Vec<String>) -> Repointed;
        /// The first `<img>` shown in `html`.
        fn html_image(html: &str) -> HtmlImage;
        /// Contents of gzip data (all members), or nothing if it is not valid
        /// gzip or longer than `limit` bytes.
        fn gunzip_bounded(data: &[u8], limit: usize) -> Vec<u8>;
        /// Unpacks a TextPack into `folder` (there, and empty): its files in
        /// "bundle", and in "kept.zip" the entries that are not used. The
        /// error is a sentence for the user.
        fn pack_unpack(zip: &[u8], folder: &str) -> Result<Unpacked>;
        /// A TextPack of these files in the folder `root` in it, with the
        /// entries of `kept` (a "kept.zip", or nothing) as they are. `time`:
        /// a date and time as ZIP has them.
        fn pack_build(root: &str, parts: &Vec<PackPart>, kept: &[u8], time: u32) -> Result<Vec<u8>>;
        /// Where the English words of `text` (UTF-16) may be divided at the
        /// end of a line: offsets into it, ascending.
        fn hyphen_points(text: &[u16]) -> Vec<u32>;
        /// A formula (without dollar signs) as MathML.
        fn tex_to_mathml(tex: &str, display: bool) -> MathMl;
    }
}

// A panic must not reach the bridge: cxx aborts the process there, and the
// session restore would reopen the same document and abort again. Every
// bridged function runs its body through `guarded` and gives a neutral
// result instead (the document shown as plain text, nothing found, the text
// unchanged, an error). The accessors on Document only read fields.

/// `f()`, or `fallback()` if `f` panics.
fn guarded<T>(f: impl FnOnce() -> T, fallback: impl FnOnce() -> T) -> T {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).unwrap_or_else(|_| fallback())
}

/// The whole text as one plain code block: the document is still shown
/// (and editable) when parsing it panicked.
fn unparsed_blocks(markdown: &str) -> Vec<ffi::Block> {
    if markdown.is_empty() {
        return Vec::new();
    }
    vec![ffi::Block {
        kind: ffi::BlockKind::Code,
        first_line: 0,
        last_line: markdown.lines().count().saturating_sub(1),
        html: String::new(),
        lang: String::new(),
        text: markdown.to_owned(),
        inline_math: Vec::new(),
        has_remote_image: false,
        has_picture: false,
        note: 0,
        details: 0,
        closes: 0,
        starts_open: false,
        rest: String::new(),
    }]
}

fn gunzip_bounded(data: &[u8], limit: usize) -> Vec<u8> {
    guarded(|| gzip::gunzip_bounded(data, limit), Vec::new)
}

fn tex_to_mathml(tex: &str, display: bool) -> ffi::MathMl {
    match guarded(|| mathml::convert(tex, display), || Err("it could not be read".into())) {
        Ok(markup) => ffi::MathMl { markup, error: String::new() },
        Err(error) => ffi::MathMl { markup: String::new(), error },
    }
}

fn pack_unpack(zip: &[u8], folder: &str) -> Result<ffi::Unpacked, String> {
    guarded(|| pack::unpack(zip, folder), || Err("It could not be read.".to_owned()))
}

fn pack_build(root: &str, parts: &Vec<ffi::PackPart>, kept: &[u8], time: u32) -> Result<Vec<u8>, String> {
    guarded(|| pack::build(root, parts, kept, time), || Err("It could not be made.".to_owned()))
}

fn hyphen_points(text: &[u16]) -> Vec<u32> {
    guarded(|| hyphenation::points(text), Vec::new)
}

fn blocks(markdown: &str, options: &ffi::RenderOptions) -> Vec<ffi::Block> {
    guarded(|| render::blocks(markdown, options), || unparsed_blocks(markdown))
}

use render::Document;

fn parse(markdown: &str, options: &ffi::RenderOptions) -> Box<Document> {
    guarded(
        || Box::new(Document::parse_large(markdown, options)),
        || Box::new(Document::unparsed(markdown, unparsed_blocks(markdown))),
    )
}

fn reparse(previous: &Document, markdown: &str, options: &ffi::RenderOptions) -> Box<Document> {
    guarded(
        || Box::new(render::reparse(previous, markdown, options)),
        || parse(markdown, options),
    )
}

use mermaid::RenderCancel;

fn new_render_cancel() -> Box<RenderCancel> {
    Box::new(RenderCancel::new())
}

fn mermaid_drawing(
    code: &str,
    theme: &str,
    font_size: f32,
    on_paper: bool,
    cancel: &RenderCancel,
) -> Result<ffi::DiagramDrawing, String> {
    guarded(|| mermaid::drawing(code, theme, font_size, on_paper, cancel), || Err("The diagram renderer failed.".to_owned()))
}

fn set_diagram_time_limit_ms(ms: u32) {
    merman_svg::set_time_limit_ms(ms);
}

fn set_mermaid_renderer(name: &str) {
    mermaid::set_renderer(mermaid::Renderer::named(name));
}

fn graphviz_drawing(code: &str, font_size: f32, cancel: &RenderCancel) -> Result<ffi::DiagramDrawing, String> {
    guarded(|| graphviz::drawing_for(code, font_size, cancel), || Err("The diagram renderer failed.".to_owned()))
}

fn heading_slug(text: &str) -> String {
    guarded(|| render::slug(text), String::new)
}

fn algorithm_style(markdown: &str) -> u8 {
    guarded(|| render::algorithm_style(markdown), || 0)
}

fn pseudocode_error(code: &str) -> String {
    guarded(
        || render::pseudocode::render(code, 1, true, 1, Default::default()).err().unwrap_or_default(),
        || "cannot be read".to_owned(),
    )
}

fn format_markdown(markdown: &str) -> String {
    guarded(|| format::format(markdown), || markdown.to_owned())
}

fn rebase_links(text: &str, from_dir: &str, to_dir: &str) -> String {
    guarded(|| links::rebase(text, from_dir, to_dir), || text.to_owned())
}

fn bare_algorithms(markdown: &str) -> Vec<ffi::BareAlgorithm> {
    guarded(|| algorithms::bare(markdown), Vec::new)
}

fn link_targets(markdown: &str) -> Vec<ffi::LinkTarget> {
    guarded(|| links::targets(markdown), Vec::new)
}

fn picture_spans(markdown: &str, options: &ffi::RenderOptions) -> Vec<ffi::PictureSpan> {
    guarded(|| pictures::spans(markdown, options), Vec::new)
}

fn repoint_pictures(markdown: &str, options: &ffi::RenderOptions, to: &Vec<String>) -> ffi::Repointed {
    guarded(
        || pictures::repoint(markdown, options, to),
        || ffi::Repointed {
            text: markdown.to_owned(),
            failed: (0..to.len()).filter(|&i| !to[i].is_empty()).collect(),
        },
    )
}

fn html_image(html: &str) -> ffi::HtmlImage {
    guarded(
        || pictures::html_image(html),
        || ffi::HtmlImage {
            found: false,
            src: String::new(),
            alt: String::new(),
        },
    )
}

fn table_info(text: &str, line: usize, column: usize) -> ffi::TableInfo {
    guarded(
        || table::info(text, line, column),
        || ffi::TableInfo {
            found: false,
            first_line: 0,
            last_line: 0,
            rows: 0,
            cols: 0,
            row: 0,
            col: 0,
            alignment: 0,
            aligned: true,
            html: false,
            available: 0,
        },
    )
}

fn table_edit(text: &str, line: usize, op: ffi::TableOp, row: usize, col: usize, arg: &str) -> ffi::TableEdit {
    guarded(
        || table::edit(text, line, op, row, col, arg),
        || ffi::TableEdit {
            ok: false,
            changed: false,
            remove: false,
            first_line: 0,
            last_line: 0,
            replacement: String::new(),
            caret_line: 0,
            caret_column: 0,
            keep_before: 0,
            keep_after: 0,
        },
    )
}

#[allow(clippy::too_many_arguments)]
fn table_edit_range(
    text: &str,
    line: usize,
    op: ffi::TableOp,
    row: usize,
    col: usize,
    rows: usize,
    cols: usize,
    arg: &str,
) -> ffi::TableEdit {
    guarded(
        || table::edit_range(text, line, op, row, col, rows, cols, arg),
        || ffi::TableEdit {
            ok: false,
            changed: false,
            remove: false,
            first_line: 0,
            last_line: 0,
            replacement: String::new(),
            caret_line: 0,
            caret_column: 0,
            keep_before: 0,
            keep_after: 0,
        },
    )
}

fn table_cell(text: &str, line: usize, row: usize, col: usize) -> ffi::TableCell {
    guarded(
        || table::cell(text, line, row, col),
        || ffi::TableCell { found: false, line: 0, start: 0, end_line: 0, end: 0, text: String::new() },
    )
}

fn outline(markdown: &str) -> Vec<ffi::Heading> {
    guarded(|| headings(markdown), Vec::new)
}

/// Headings in document order.
pub fn headings(markdown: &str) -> Vec<ffi::Heading> {
    let arena = Arena::new();
    let root = parse_document(&arena, markdown, &md::options(true, false));
    root.descendants().filter_map(heading).collect()
}

fn heading<'a>(node: &'a AstNode<'a>) -> Option<ffi::Heading> {
    let data = node.data();
    let NodeValue::Heading(h) = &data.value else {
        return None;
    };
    let mut text = String::new();
    md::plain_text(node, &mut text);
    Some(ffi::Heading {
        level: h.level,
        text,
        line: data.sourcepos.start.line,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn outline_lists_headings_with_lines() {
        let doc = "---\ntitle: x\n---\n# One\n\ntext\n\n## Two *em*\n\n> # Quoted\n\n```\n# not a heading\n```\n";
        let got: Vec<_> = outline(doc)
            .into_iter()
            .map(|h| (h.level, h.text, h.line))
            .collect();
        assert_eq!(
            got,
            vec![
                (1, "One".to_string(), 4),
                (2, "Two em".to_string(), 8),
                (1, "Quoted".to_string(), 10),
            ]
        );
    }

    #[test]
    fn outline_of_plain_text_is_empty() {
        assert!(outline("just text\n").is_empty());
    }

    #[test]
    fn panics_give_the_fallback() {
        assert_eq!(guarded(|| -> Vec<u8> { panic!("deliberate") }, Vec::new), Vec::<u8>::new());
        assert_eq!(guarded(|| 1, || 2), 1);
        let text = "# One\n\ntext";
        assert_eq!(
            guarded(|| -> String { panic!("deliberate") }, || text.to_owned()),
            text
        );
        // What parse and reparse are left with.
        let blocks = unparsed_blocks(text);
        assert_eq!(blocks.len(), 1);
        assert_eq!(blocks[0].kind, ffi::BlockKind::Code);
        assert_eq!((blocks[0].first_line, blocks[0].last_line), (0, 2));
        assert_eq!(blocks[0].text, text);
        assert!(unparsed_blocks("").is_empty());
        let options = ffi::RenderOptions {
            breaks: false,
            linkify: false,
            typographer: false,
            math: true,
            front_matter: 0,
            diagram: 0,
            algorithm_style: 0,
        };
        let doc = guarded(
            || -> Box<Document> { panic!("deliberate") },
            || Box::new(Document::unparsed(text, unparsed_blocks(text))),
        );
        assert_eq!(doc.blocks(), &blocks);
        // The next version is parsed from scratch, as if new.
        let next = reparse(&doc, text, &options);
        assert!(!next.spliced());
        assert_eq!(next.blocks(), &render::blocks(text, &options));
    }
}
