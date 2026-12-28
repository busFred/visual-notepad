//! Mermaid diagrams: a renderer lays the diagram out as SVG (merman, with
//! Mermaid's Dagre layout, see merman_svg.rs; or mermaid-rs-renderer), usvg
//! reads that (turning its text into outlines, with the fonts it was laid
//! out with) and it is handed to Qt as shapes, which stay sharp at any zoom
//! and print as vector graphics.

use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, OnceLock};

use mermaid_rs_renderer::{DiagramKind, Graph, LayoutConfig, Theme, compute_layout, parse_mermaid_strict, render_svg};
use resvg::tiny_skia::{PathSegment, Transform};
use resvg::usvg::{self, fontdb};

use crate::ffi;

/// Diagram text is in the app's bundled Selawik on every system, as Markdown
/// text is (see `docs/design.md`), so a diagram is laid out and drawn the
/// same everywhere. It covers Latin scripts only: other text falls back to
/// the system's fonts, by the rest of the theme's family list.
pub(crate) const BUNDLED_FAMILY: &str = "Selawik";
pub(crate) const BUNDLED_FONTS: [&[u8]; 3] = [
    include_bytes!("../../resources/fonts/Selawik-Regular.ttf"),
    include_bytes!("../../resources/fonts/Selawik-Semibold.ttf"),
    include_bytes!("../../resources/fonts/Selawik-Bold.ttf"),
];

/// The bundled fonts and, for what they lack, the system's. System fonts are
/// slow to scan, so this is done once. The first call also has the Mermaid
/// renderer measure text with these fonts (it would otherwise use whatever
/// the system has), so it must come before any layout.
pub(crate) fn fonts() -> Arc<fontdb::Database> {
    #[cfg(test)]
    tests::CALLS.with_borrow_mut(|calls| calls.push("fonts"));
    static FONTS: OnceLock<Arc<fontdb::Database>> = OnceLock::new();
    FONTS
        .get_or_init(|| {
            let mut db = fontdb::Database::new();
            for data in BUNDLED_FONTS {
                db.load_font_data(data.to_vec());
            }
            db.load_system_fonts();
            let db = Arc::new(db);
            mermaid_rs_renderer::set_font_database(db.clone());
            db
        })
        .clone()
}

/// The font family list of diagram text: the bundled font, then (for what
/// it lacks) the "modern" theme's list.
pub(crate) const FONT_FAMILY: &str = "Selawik, Inter, ui-sans-serif, system-ui, -apple-system, \"Segoe UI\", \"DejaVu Sans\", \"Liberation Sans\", sans-serif, \"Noto Color Emoji\", \"Apple Color Emoji\", \"Segoe UI Emoji\"";

/// Which library lays a Mermaid diagram out.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Renderer {
    /// merman, with Mermaid's own Dagre layout (merman_svg.rs).
    Merman,
    /// mermaid-rs-renderer (the patched copy in `vendor/`).
    Legacy,
}

impl Renderer {
    /// The renderer the app's hidden setting names: "legacy" for
    /// mermaid-rs-renderer, anything else (and nothing) for merman.
    pub fn named(name: &str) -> Renderer {
        if name.trim().eq_ignore_ascii_case("legacy") { Renderer::Legacy } else { Renderer::Merman }
    }
}

/// A render the app may call off from another thread: when the diagram's
/// block changed, or its view or print closed, before it was done. merman
/// stops at its next check (see `merman_svg::svg_for`), the steps after it
/// at theirs (see `Stop`). A render called off gives "cancelled", which the
/// app throws away.
///
/// It also tells, once the render is done, whether "diagram too large"
/// meant it ran out of time (see `out_of_time`).
pub struct RenderCancel {
    control: merman::OperationControl,
    out_of_time: AtomicBool,
}

impl RenderCancel {
    pub fn new() -> Self {
        RenderCancel { control: merman::OperationControl::new(), out_of_time: AtomicBool::new(false) }
    }

    pub fn cancel(&self) {
        self.control.cancel();
    }

    pub fn is_cancelled(&self) -> bool {
        self.control.is_cancelled()
    }

    /// Whether the render was refused as too large at or past its deadline:
    /// not for its size, maybe only for how busy the machine was. (A diagram
    /// too large by the limits on size that happened to take that long too
    /// counts as well.)
    pub fn out_of_time(&self) -> bool {
        self.out_of_time.load(Ordering::Relaxed)
    }
}

/// When the steps after the layout stop (reading the SVG, the checks on
/// it, usvg's tree, the shapes): once the render is called off, and at the
/// deadline merman had (`merman_svg::deadline`), which covers them too. Each
/// checks it as it goes, as merman does: an SVG merman finished just in time
/// (3000 journey tasks: 2.9 MB) took usvg and the rest about as long again.
/// The default stops never.
#[derive(Clone, Default)]
pub(crate) struct Stop {
    pub(crate) deadline: Option<std::time::Instant>,
    cancel: Option<merman::OperationControl>,
}

impl Stop {
    pub(crate) fn new(deadline: Option<std::time::Instant>, cancel: &RenderCancel) -> Self {
        Stop { deadline, cancel: Some(cancel.control.clone()) }
    }

    /// Whether it is time to stop.
    fn reached(&self) -> bool {
        self.cancel.as_ref().is_some_and(merman::OperationControl::is_cancelled)
            || crate::text_width::scan_refused()
            || self.deadline.is_some_and(|deadline| std::time::Instant::now() >= deadline)
    }

    /// Marks `cancel` out of time if `result` is "diagram too large" and the
    /// deadline has passed: by it, or by a limit on size checked late.
    pub(crate) fn tell_out_of_time<T>(&self, result: &Result<T, String>, cancel: &RenderCancel) {
        if result.as_ref().is_err_and(|error| error == "diagram too large")
            && self.deadline.is_some_and(|deadline| std::time::Instant::now() >= deadline)
        {
            cancel.out_of_time.store(true, Ordering::Relaxed);
        }
    }

    /// "cancelled" once called off, else "diagram too large" past the
    /// deadline.
    pub(crate) fn check(&self) -> Result<(), String> {
        if self.cancel.as_ref().is_some_and(merman::OperationControl::is_cancelled) {
            Err(String::from(crate::merman_svg::CANCELLED))
        } else if self.reached() {
            Err(String::from("diagram too large"))
        } else {
            Ok(())
        }
    }
}

/// How many elements, or shapes, between checks of a `Stop`.
const STOP_CHECK_INTERVAL: usize = 1024;

/// Whether diagrams are laid out by merman rather than mermaid-rs-renderer
/// (kept for a release as a fallback, see `set_mermaid_renderer`).
static USE_MERMAN: AtomicBool = AtomicBool::new(true);

/// The renderer `drawing` uses from now on.
pub fn set_renderer(renderer: Renderer) {
    USE_MERMAN.store(renderer == Renderer::Merman, Ordering::Relaxed);
}

fn renderer() -> Renderer {
    if USE_MERMAN.load(Ordering::Relaxed) { Renderer::Merman } else { Renderer::Legacy }
}

/// `theme` with the bundled font first in its family list.
pub(crate) fn with_bundled_font(mut theme: Theme) -> Theme {
    theme.font_family = format!("{BUNDLED_FAMILY}, {}", theme.font_family);
    theme
}

/// "auto" follows the app's light theme with the modern look.
fn theme(name: &str) -> Theme {
    let mut theme = match name {
        "auto" | "" => Theme::modern(),
        other => Theme::from_name(other).unwrap_or_else(Theme::modern),
    };
    if name == "auto" || name.is_empty() {
        theme.background = String::from("transparent");
    }
    with_bundled_font(theme)
}

/// Longest diagram source (bytes) that is laid out. Real diagrams are a few
/// KB; layout time and memory grow with the source, so a pasted blob must not
/// keep a worker busy for minutes.
const MAX_SOURCE_BYTES: usize = 100 * 1024;
/// Deepest nesting of braces and brackets in a directive line (`%%{init:
/// …}%%`). The parser reads its settings with json5, which recurses at each
/// level: 24,000 levels (72 KB) overflowed an 8 MB stack and 3,000 a 1 MB
/// one (Windows' default for the GUI thread, which draws when printing),
/// which no catch_unwind survives. Real settings nest a few levels.
const MAX_DIRECTIVE_NESTING: usize = 64;
/// Largest SVG (bytes) that is parsed.
const MAX_SVG_BYTES: usize = 16 * 1024 * 1024;
/// Most floats (two a point) the outlines of a diagram may have: about 12
/// MiB as Qt keeps them (24 bytes a point), a fifth of the GUI's diagram
/// cache. A 300-box flowchart has some 260 000.
const MAX_POINT_FLOATS: usize = 1024 * 1024;
/// Most shapes (each some 100 bytes, besides its points) a diagram may
/// have. The 300-node flowchart below has about 3000.
const MAX_SHAPES: usize = 200_000;

/// Longest layout (milliseconds) a diagram may be expected to need.
///
/// mermaid-rs-renderer cannot be told to stop once a layout has begun, and
/// its edge routing grows with the square of the number of edges: measured
/// here (release build, one thread), flowcharts of 40, 80 and 120 edges took
/// 0.1 to 0.8, 0.9 to 1.4 and 2 to 2.6 s depending on their shape, 400 edges
/// of diamonds 23 s, and 1200 edges two minutes. A hard deadline is not
/// possible (an abandoned thread would go on burning CPU), so the size of
/// the diagram is limited before the layout starts.
const MAX_LAYOUT_MS: f64 = 1500.0;
/// Most non-blank source lines of a diagram kind without a cost model below
/// (journey and C4 take about 1 s at 2500 lines).
const MAX_OTHER_LINES: usize = 3000;
/// Pictures carried in a diagram's SVG: most different ones, most pixels
/// they may have together once decoded (64 Mpx: 256 MiB), and most times
/// they may be drawn. A diagram's text can add pictures and references to
/// them (`<use>`), each decoded on its own were it a copy.
const MAX_PICTURES: usize = 64;
const MAX_PICTURE_PIXELS: u64 = 64 * 1024 * 1024;
const MAX_PICTURE_DRAWS: usize = 4096;

/// Rough worst-case layout time in milliseconds from what the parser found,
/// or `None` for a kind that scales linearly (measured up to 100 KB of
/// source in well under a second). The models are quadratic in the number of
/// edges, with coefficients taken from the slowest shapes tried: complete and
/// bipartite graphs, diamond chains, rings with back edges, trees, fans.
fn estimated_layout_ms(graph: &Graph) -> Option<f64> {
    let edges = graph.edges.len() as f64;
    let quadratic = |coefficient: f64, size: f64| Some(coefficient * size * size);
    match graph.kind {
        DiagramKind::Flowchart => {
            // Edges that join others (several arrive at one node) must be
            // routed around them and cost the most; edges that fork cost
            // about 0.7 of that (a fan of 120 edges takes 2 s, a tree of
            // 300 edges 3.7 s); an edge on a plain path 1/8 (a chain of 300
            // boxes takes 0.3 s, 1000 of them 3.7 s).
            let mut out_degree: HashMap<&str, u32> = HashMap::new();
            let mut in_degree: HashMap<&str, u32> = HashMap::new();
            for edge in &graph.edges {
                *out_degree.entry(edge.from.as_str()).or_default() += 1;
                *in_degree.entry(edge.to.as_str()).or_default() += 1;
            }
            let routed: f64 = graph
                .edges
                .iter()
                .map(|edge| {
                    if in_degree[edge.to.as_str()] > 1 {
                        1.0
                    } else if out_degree[edge.from.as_str()] > 1 {
                        0.7
                    } else {
                        0.125
                    }
                })
                .sum();
            // The linear part is what small diagrams cost per edge.
            Some(10.0 * routed + 0.1 * routed * routed)
        }
        DiagramKind::Class => quadratic(0.04, edges),
        DiagramKind::State => quadratic(0.08, edges),
        DiagramKind::Er => quadratic(0.025, edges),
        DiagramKind::Requirement => quadratic(0.04, edges),
        DiagramKind::Packet => quadratic(0.0035, edges),
        DiagramKind::Sequence | DiagramKind::ZenUML => {
            // Placing the labels compares each with the others.
            let items = edges
                + (graph.sequence_notes.len() + graph.sequence_activations.len()) as f64
                + 2.0 * graph.sequence_frames.len() as f64;
            // Every participant adds about 0.4 ms (1500 take 0.55 s).
            Some(0.0016 * items * items + 0.4 * graph.sequence_participants.len() as f64)
        }
        _ => None,
    }
}

/// True if laying the diagram out is expected to stay within `MAX_LAYOUT_MS`.
fn layout_is_affordable(code: &str, graph: &Graph) -> bool {
    match estimated_layout_ms(graph) {
        Some(ms) => ms <= MAX_LAYOUT_MS,
        None => code.lines().filter(|line| !line.trim().is_empty()).count() <= MAX_OTHER_LINES,
    }
}

/// The elements mermaid-rs-renderer (0.3) and merman write. Others
/// (`pattern`, `clipPath`, `mask`, `feImage`, ...) can only come from a
/// diagram's text that closed an attribute; some make usvg copy content many
/// times. merman's `use`, `filter`, `feDropShadow`, `desc` and `clipPath` are
/// admitted only as merman writes them (see `check_markup`).
const MERMAID_ELEMENTS: &[&str] = &[
    "svg", "g", "defs", "style", "title", "a", "rect", "path", "line", "circle", "ellipse", "polygon", "polyline", "text",
    "tspan", "marker", "symbol", "stop", "linearGradient", "image", "use", "filter", "feDropShadow", "desc", "clipPath",
];
/// What a label merman draws by reference (`use`) may hold: its text, the
/// box behind it, and the groups and viewport around them; and, for a
/// formula (`$$…$$`), its glyphs as paths (counted where they are drawn, as
/// all of a label is), and an emoji as a PNG carried in the SVG.
const LABEL_ELEMENTS: &[&str] = &["g", "svg", "rect", "text", "tspan", "path"];
/// Most characters one text may have: usvg lays a text out in time that
/// grows with the square of its length (88 000 characters took 12 s).
const MAX_TEXT_CHARS: usize = 10_000;
/// Most elements usvg may build from a diagram's SVG, with the copies of
/// marker content that shapes draw. The 300-node flowchart below has
/// about 4500 (Gantt charts of 2000 tasks 16 000).
const MAX_SVG_ELEMENTS: usize = 200_000;
/// Deepest nesting of elements (Mermaid's is under 10).
const MAX_SVG_DEPTH: usize = 64;
/// Most bytes of picture data (as written in the SVG, with the copies
/// markers draw) usvg may decode.
const MAX_PICTURE_DATA: usize = 32 * 1024 * 1024;

const MARKUP_ERROR: &str = "diagram text contains SVG markup";

/// Shapes usvg draws markers on: all its basic shapes, not only paths.
const MARKED_SHAPES: &[&str] = &["path", "line", "polyline", "polygon", "rect", "circle", "ellipse"];

/// Largest radius (user units) of an arc, circle, ellipse or rounded
/// corner. kurbo draws an arc with more curves the larger its radius (at
/// usvg's tolerance about 22 a turn at this radius, 3.9 million at 1e38),
/// and svgtypes hands those of a path's arc over one at a time from the
/// front of a list, which takes the square of their number. Mermaid's radii
/// are under a thousand.
const MAX_RADIUS: f64 = 1e7;
/// Most outline points the shapes of a diagram's SVG may have, with the
/// copies markers draw, counted before usvg builds them: as many as Qt may
/// be handed (`MAX_POINT_FLOATS`). Text, outlined by usvg, is not counted.
const MAX_SHAPE_POINTS: usize = MAX_POINT_FLOATS / 2;
/// Points a copy of a marker adds besides its content (the rectangle it
/// is clipped to).
const MARKER_CLIP_POINTS: usize = 8;

/// What drawing an element adds to usvg's tree: elements, bytes of
/// picture data and outline points.
#[derive(Clone, Copy, Default)]
struct Cost {
    elements: usize,
    picture_data: usize,
    points: usize,
}

impl Cost {
    fn add(&mut self, other: Cost) {
        self.elements += other.elements;
        self.picture_data += other.picture_data;
        self.points += other.points;
    }
}

/// Points kurbo draws an arc of `radius` turning `sweep` radians with (as
/// `kurbo::Arc::append_iter` at usvg's tolerance, 0.1), or `None` when its
/// radius is too large.
fn arc_points(radius: f64, sweep: f64) -> Option<usize> {
    if !(radius <= MAX_RADIUS) || !sweep.is_finite() {
        return None;
    }
    let curves = (1.1163 * radius / 0.1).powf(1.0 / 6.0).max(3.999_999);
    Some(3 * (curves * sweep.abs() / std::f64::consts::TAU).ceil() as usize)
}

/// Points of path data `d` as usvg builds it (an upper bound), following
/// the current point as svgtypes does, or `None` when an arc is too large.
fn path_points(d: &str) -> Option<usize> {
    use svgtypes::PathSegment as S;
    let (mut x, mut y, mut start_x, mut start_y) = (0.0f64, 0.0f64, 0.0f64, 0.0f64);
    let mut points = 0usize;
    // usvg stops at the first error, as here.
    for segment in svgtypes::PathParser::from(d).map_while(Result::ok) {
        let (abs, to_x, to_y, segment_points) = match segment {
            S::MoveTo { abs, x, y } | S::LineTo { abs, x, y } => (abs, x, y, 1),
            S::HorizontalLineTo { abs, x: to } => (abs, to, if abs { y } else { 0.0 }, 1),
            S::VerticalLineTo { abs, y: to } => (abs, if abs { x } else { 0.0 }, to, 1),
            S::CurveTo { abs, x, y, .. } | S::SmoothCurveTo { abs, x, y, .. } => (abs, x, y, 3),
            S::Quadratic { abs, x, y, .. } | S::SmoothQuadratic { abs, x, y } => (abs, x, y, 2),
            S::EllipticalArc { abs, rx, ry, x_axis_rotation, large_arc, sweep, x: to_x, y: to_y } => {
                let to = if abs { (to_x, to_y) } else { (x + to_x, y + to_y) };
                if ![rx, ry, x_axis_rotation, to.0, to.1].iter().all(|v| v.is_finite()) {
                    return None;
                }
                let arc = kurbo::SvgArc {
                    from: kurbo::Point::new(x, y),
                    to: kurbo::Point::new(to.0, to.1),
                    radii: kurbo::Vec2::new(rx, ry),
                    x_rotation: x_axis_rotation.to_radians(),
                    large_arc,
                    sweep,
                };
                let arc_points = match kurbo::Arc::from_svg_arc(&arc) {
                    Some(arc) => arc_points(arc.radii.x.max(arc.radii.y), arc.sweep_angle)?,
                    None => 1,
                };
                (true, to.0, to.1, arc_points)
            }
            S::ClosePath { .. } => {
                // (A segment after it starts again with a move.)
                (true, start_x, start_y, 2)
            }
        };
        (x, y) = if abs { (to_x, to_y) } else { (x + to_x, y + to_y) };
        if matches!(segment, S::MoveTo { .. }) {
            (start_x, start_y) = (x, y);
        }
        points += segment_points;
    }
    Some(points)
}

/// Outline points usvg builds for a shape (an upper bound), or an error
/// for a radius too large or in units Mermaid does not write (they depend
/// on fonts and the viewport).
fn shape_points(node: &usvg::roxmltree::Node) -> Result<usize, String> {
    let too_large = || String::from("diagram too large");
    // By name in any namespace (usvg also reads `d` in SVG's).
    let value = |name: &str| node.attributes().find(|a| a.name() == name).map_or("", |a| a.value());
    // The largest of `names` given, as plain numbers or pixels; one that
    // does not parse is left out by usvg too.
    let radius = |names: &[&str]| -> Result<f64, String> {
        let mut radius = 0.0f64;
        for attribute in node.attributes().filter(|a| names.contains(&a.name())) {
            let Ok(length) = attribute.value().parse::<svgtypes::Length>() else { continue };
            if !matches!(length.unit, svgtypes::LengthUnit::None | svgtypes::LengthUnit::Px) {
                return Err(String::from(MARKUP_ERROR));
            }
            radius = radius.max(length.number.abs());
        }
        Ok(radius)
    };
    // Four quarter turns, the lines between them, a move and a close.
    let rounded = |radius: f64| arc_points(radius, std::f64::consts::FRAC_PI_2).map(|arc| 4 * arc + 6).ok_or_else(too_large);
    match node.tag_name().name() {
        "path" => path_points(value("d")).ok_or_else(too_large),
        "circle" => rounded(radius(&["r"])?),
        "ellipse" | "rect" => rounded(radius(&["rx", "ry"])?),
        "line" => Ok(2),
        "polyline" | "polygon" => Ok(svgtypes::PointsParser::from(value("points")).count() + 2),
        _ => Ok(0),
    }
}

/// Refuses an SVG that usvg would turn into a tree far larger than the SVG
/// itself; else the outline points its shapes will have. A diagram's text
/// reaches the SVG as written in places (a sequence diagram's box colour,
/// a `style` line), so it can add markup that multiplies: references
/// (`use`) and markers that draw content at each point of a path, nested;
/// usvg's own limit is a million elements per SVG, which is gigabytes.
/// Mermaid writes no markers within markers, nor sets markers in CSS, so
/// those are refused, and what markers copy is counted, outlines included
/// (each copy carries all of a marker's). A shape's outline is counted from
/// its data before usvg builds it: an arc's grows with its radius.
///
/// merman draws each label once by reference: a `use` of a group in `defs`
/// that holds only the label's text and box. Exactly that is admitted, each
/// group drawn at most once and counted again where it is drawn, under no
/// marker property its box would inherit; any other `use` is refused. Its
/// drop shadows (`filter` in `defs` holding exactly one `feDropShadow`,
/// which the shapes leave out, and usvg is told to: see `NO_FILTERS`) are
/// admitted, other filter content refused. So are its accessible description (`desc`,
/// text only, at the top) and its treemap labels' clipping: a `clipPath`
/// named once, of one plain rectangle at most, which usvg builds once
/// however many labels use it (by default it caches clip paths by name);
/// no CSS may set a clip path (but `none`) or rule.
///
/// Markers are followed as usvg follows them, and anything this cannot
/// follow the same way is refused rather than guessed at: a reference is
/// read with svgtypes (as usvg reads it: quotes, spaces; roxmltree has
/// already decoded entities) and must name a marker; a name must be given
/// once, by a plain `id` (usvg also takes `xml:id`, and the last element of
/// a name, which may be one it leaves out of its tree); and no element may
/// give an attribute twice (usvg reads `marker-end` and `xml:marker-end`
/// alike, and takes the first).
fn check_markup(doc: &usvg::roxmltree::Document, stop: &Stop) -> Result<usize, String> {
    fn element_name<'a>(node: &usvg::roxmltree::Node<'a, '_>) -> &'a str {
        node.tag_name().name()
    }
    let refused = || String::from(MARKUP_ERROR);
    let too_large = || String::from("diagram too large");
    // CSS could add markers (or anything) where Mermaid has none, or clip
    // what it does not: in a `style` attribute, or a style sheet.
    let bad_css = |css: &str, sheet: bool| {
        css.contains('\\') || css_sets_marker(css) || css_sets_clip(css) || css_declares_unadmitted(css, sheet)
    };
    // How many elements have each name; no attribute given twice.
    let mut names: HashMap<&str, usize> = HashMap::new();
    let mut given = std::collections::HashSet::new();
    for (index, node) in doc.descendants().filter(|n| n.is_element()).enumerate() {
        if index % STOP_CHECK_INTERVAL == 0 {
            stop.check()?;
        }
        given.clear();
        if !node.attributes().all(|a| given.insert(a.name())) {
            return Err(refused());
        }
        for attribute in node.attributes().filter(|a| a.name() == "id") {
            if attribute.namespace().is_some() {
                return Err(refused());
            }
            *names.entry(attribute.value()).or_default() += 1;
        }
    }
    // What each marker draws: its elements, picture data and outlines,
    // and the rectangle it is clipped to. (Text, laid out again for each
    // copy, Mermaid does not put in markers.)
    let mut markers: HashMap<&str, Cost> = HashMap::new();
    stop.check()?;
    for marker in doc.descendants().filter(|n| n.is_element() && element_name(n) == "marker") {
        let mut size = Cost { points: MARKER_CLIP_POINTS, ..Cost::default() };
        for node in marker.descendants() {
            if node.is_text() && node.text().is_some_and(|text| !text.trim().is_empty()) {
                return Err(refused());
            } else if node.is_element() {
                size.elements += 1;
                if element_name(&node) == "image" {
                    size.picture_data += node.attributes().filter(|a| a.name() == "href").map(|a| a.value().len()).sum::<usize>();
                }
                size.points += shape_points(&node)?;
            }
        }
        if let Some(id) = marker.attribute("id") {
            if names.get(id) != Some(&1) {
                return Err(refused());
            }
            markers.insert(id, size);
        }
    }
    // merman's labels, by name: what drawing one adds. A group in `defs`
    // holding only what a label holds, named once.
    let mut labels: HashMap<&str, Cost> = HashMap::new();
    stop.check()?;
    for group in doc.descendants().filter(|n| {
        n.is_element() && element_name(n) == "g" && n.parent_element().is_some_and(|p| element_name(&p) == "defs")
    }) {
        let Some(id) = group.attribute("id").filter(|id| names.get(id) == Some(&1)) else { continue };
        let mut size = Cost::default();
        // (Nor under a marker property it could inherit.)
        let mut label = !group.ancestors().any(|a| a.attributes().any(|a| a.name().starts_with("marker")));
        for node in group.descendants().filter(|n| n.is_element()) {
            // (A formula's emoji: a PNG carried in the SVG, nothing else.)
            let picture = element_name(&node) == "image"
                && node.attributes().filter(|a| a.name() == "href").all(|a| a.value().starts_with("data:image/png;base64,"));
            if !(LABEL_ELEMENTS.contains(&element_name(&node)) || picture)
                || node.attributes().any(|a| a.name().starts_with("marker"))
            {
                label = false;
                break;
            }
            size.elements += 1;
            size.points += shape_points(&node)?;
            if picture {
                size.picture_data += node.attributes().filter(|a| a.name() == "href").map(|a| a.value().len()).sum::<usize>();
            }
        }
        if label {
            labels.insert(id, size);
        }
    }
    let mut drawn_labels = std::collections::HashSet::new();
    // What a `marker-start` or `marker-end` value draws: nothing for `none`
    // (as usvg compares it), else the marker it names.
    let marker_of = |value: &str| -> Result<Option<Cost>, String> {
        if value == "none" {
            return Ok(None);
        }
        let name = svgtypes::FuncIRI::from_str(value).map_err(|_| refused())?.0;
        markers.get(name).copied().map(Some).ok_or_else(refused)
    };
    // Per element, by node id: its depth, whether it is in a marker, and
    // what the markers it draws (as set on it or a group around it) hold.
    #[derive(Clone, Copy, Default)]
    struct Inherited {
        depth: usize,
        in_marker: bool,
        start: Option<Cost>,
        end: Option<Cost>,
    }
    let mut state: HashMap<usize, Inherited> = HashMap::new();
    let mut total = Cost::default();
    stop.check()?;
    for (index, node) in doc.descendants().filter(|n| n.is_element()).enumerate() {
        if index % STOP_CHECK_INTERVAL == STOP_CHECK_INTERVAL - 1 {
            stop.check()?;
        }
        let name = element_name(&node);
        if !MERMAID_ELEMENTS.contains(&name) {
            return Err(refused());
        }
        let mut here = node.parent_element().and_then(|p| state.get(&p.id().get_usize()).copied()).unwrap_or_default();
        here.depth += 1;
        if here.depth > MAX_SVG_DEPTH {
            return Err(too_large());
        }
        if name == "marker" {
            // A marker inside one that draws markers would draw them too.
            if here.in_marker || here.start.is_some() || here.end.is_some() {
                return Err(refused());
            }
            here.in_marker = true;
        }
        let parent_name = node.parent_element().map(|p| element_name(&p));
        match name {
            // A clip's one rectangle: where it is, and no more.
            _ if parent_name == Some("clipPath")
                && (name != "rect" || node.attributes().any(|a| !["x", "y", "width", "height"].contains(&a.name()))) =>
            {
                return Err(refused());
            }
            // A label, drawn once (not in a marker, which would copy it).
            "use" => {
                let href = node.attributes().find(|a| a.name() == "href").ok_or_else(refused)?.value();
                let id = svgtypes::IRI::from_str(href).map_err(|_| refused())?.0;
                let label = labels.get(id).copied().ok_or_else(refused)?;
                if here.in_marker || !drawn_labels.insert(id) {
                    return Err(refused());
                }
                total.add(label);
            }
            // In `defs`, holding exactly one shadow: usvg copies a filter's
            // primitives for every element that uses it.
            "filter"
                if parent_name != Some("defs")
                    || node.attributes().any(|a| a.name() == "href")
                    || node.children().filter(|n| n.is_element()).count() != 1 =>
            {
                return Err(refused());
            }
            "feDropShadow" if parent_name != Some("filter") => return Err(refused()),
            "feDropShadow" => {}
            "desc" if node.parent_element().is_none_or(|p| p.parent_element().is_some()) => return Err(refused()),
            "desc" if node.children().any(|n| n.is_element()) => return Err(refused()),
            "clipPath"
                if here.in_marker
                    || node.attributes().any(|a| a.name() != "id")
                    || node.children().filter(|n| n.is_element()).count() > 1 =>
            {
                return Err(refused());
            }
            // Nothing else in a filter, nor in its shadow.
            _ if matches!(parent_name, Some("filter" | "feDropShadow")) => return Err(refused()),
            _ => {}
        }
        for attribute in node.attributes() {
            match attribute.name() {
                "marker" | "marker-mid" => return Err(refused()),
                "marker-start" | "marker-end" if here.in_marker => return Err(refused()),
                "marker-start" => here.start = marker_of(attribute.value())?,
                "marker-end" => here.end = marker_of(attribute.value())?,
                "style" if bad_css(attribute.value(), false) => return Err(refused()),
                "href" if name == "image" => total.picture_data += attribute.value().len(),
                _ => {}
            }
        }
        if name == "style" && node.descendants().filter_map(|n| n.text()).any(|css| bad_css(css, true)) {
            return Err(refused());
        }
        if name == "text"
            && node.descendants().filter(|n| n.is_text()).filter_map(|n| n.text()).map(|t| t.chars().count()).sum::<usize>()
                > MAX_TEXT_CHARS
        {
            return Err(too_large());
        }
        // usvg draws markers on a label's box too (its `rect`), with those
        // it inherits from the `use`, which are not counted.
        if name == "use" && (here.start.is_some() || here.end.is_some()) {
            return Err(refused());
        }
        total.elements += 1;
        if MARKED_SHAPES.contains(&name) {
            total.points += shape_points(&node)?;
            for marker in [here.start, here.end].into_iter().flatten() {
                total.add(marker);
            }
        }
        if total.elements > MAX_SVG_ELEMENTS || total.picture_data > MAX_PICTURE_DATA || total.points > MAX_SHAPE_POINTS {
            return Err(too_large());
        }
        state.insert(node.id().get_usize(), here);
    }
    Ok(total.points)
}

/// Whether CSS declares, as usvg reads it, a marker property, a clip rule
/// or a clip path other than `none`: the declarations of a `style`
/// attribute, or of a style sheet's rules (`sheet`), found by simplecss as
/// usvg finds them (a `*` before a name, say, is skipped). Names are
/// matched in any case (usvg takes only lower case): only ever more is
/// refused. With css_sets_marker and css_sets_clip, which read the text.
fn css_declares_unadmitted(css: &str, sheet: bool) -> bool {
    let unadmitted = |declaration: &simplecss::Declaration| match declaration.name.to_ascii_lowercase().as_str() {
        "marker" | "marker-start" | "marker-mid" | "marker-end" | "clip-rule" => true,
        "clip-path" => !declaration.value.eq_ignore_ascii_case("none"),
        _ => false,
    };
    if sheet {
        simplecss::StyleSheet::parse(css).rules.iter().flat_map(|rule| &rule.declarations).any(unadmitted)
    } else {
        simplecss::DeclarationTokenizer::from(css).any(|declaration| unadmitted(&declaration))
    }
}

/// CSS without its comments, in lower case.
fn plain_css(css: &str) -> String {
    let mut plain = String::with_capacity(css.len());
    let mut rest = css;
    while let Some(start) = rest.find("/*") {
        plain.push_str(&rest[..start]);
        rest = rest[start + 2..].find("*/").map_or("", |end| &rest[start + 2 + end + 2..]);
    }
    plain.push_str(rest);
    plain.to_ascii_lowercase()
}

/// Whether CSS sets a clip path other than `none` (merman's fallback
/// labels set that) or a clip rule, whatever comments it holds; merman sets
/// them only as attributes, which the markup check sees. (Escapes are
/// refused before.) Anything that reads as such a declaration counts, a
/// selector too: only ever more is refused.
fn css_sets_clip(css: &str) -> bool {
    plain_css(css).split(['{', '}', ';']).filter_map(|part| part.split_once(':')).any(|(name, value)| {
        let value = value.trim();
        let value = value.strip_suffix("!important").unwrap_or(value).trim();
        match name.trim() {
            "clip-rule" => true,
            "clip-path" => value != "none",
            _ => false,
        }
    })
}

/// Whether CSS sets a marker property (`marker`, `marker-start`, `-mid`,
/// `-end`), whatever comments it holds; a selector or class that mentions
/// markers (merman's `.marker`) is fine. (Escapes are refused before.)
fn css_sets_marker(css: &str) -> bool {
    let plain = plain_css(css);
    plain.match_indices("marker").any(|(at, _)| {
        let after = &plain[at + "marker".len()..];
        let after = ["-start", "-mid", "-end"].iter().find_map(|p| after.strip_prefix(p)).unwrap_or(after);
        after.trim_start().starts_with(':')
    })
}

/// The kind of a picture from its first bytes, if it is one Qt draws:
/// never an SVG, which usvg would read as a whole document again for each
/// time it is drawn.
fn raster_kind(data: Arc<Vec<u8>>) -> Option<usvg::ImageKind> {
    let kind: fn(Arc<Vec<u8>>) -> usvg::ImageKind = match data.as_slice() {
        [0x89, b'P', b'N', b'G', 13, 10, 26, 10, ..] => usvg::ImageKind::PNG,
        [0xff, 0xd8, 0xff, ..] => usvg::ImageKind::JPEG,
        [b'G', b'I', b'F', b'8', b'7' | b'9', b'a', ..] => usvg::ImageKind::GIF,
        [b'R', b'I', b'F', b'F', _, _, _, _, b'W', b'E', b'B', b'P', ..] => usvg::ImageKind::WEBP,
        _ => return None,
    };
    Some(kind(data))
}

/// How a diagram's SVG is read. A diagram's own text reaches the SVG (a
/// `style` line can close an attribute and add an <image>), so an image may
/// only be one carried in the SVG itself (data:, as in the C4 person icon),
/// never a file: else a document could read any local file, or a network
/// share on Windows, just by being opened. And only a raster picture (the C4
/// icons are PNGs), up to `MAX_PICTURE_DATA` bytes in all: what passes is
/// added to `decoded`.
///
/// Text is laid out, the slowest of what usvg does, only until `stop`: past
/// it, usvg finds no font, and leaves the rest of the text out (quickly); the
/// tree is then refused (see `read_svg`).
fn svg_options(font_family: String, decoded: Arc<AtomicUsize>, stop: &Stop) -> usvg::Options<'static> {
    let image_href_resolver = usvg::ImageHrefResolver {
        resolve_data: Box::new(move |_, data, _| {
            if decoded.fetch_add(data.len(), Ordering::Relaxed) + data.len() > MAX_PICTURE_DATA {
                return None;
            }
            raster_kind(data)
        }),
        resolve_string: Box::new(|_, _| None),
    };
    let select_font = usvg::FontResolver::default_font_selector();
    let (font_stop, fallback_stop) = (stop.clone(), stop.clone());
    let font_resolver = usvg::FontResolver {
        select_font: Box::new(move |font, db| if font_stop.reached() { None } else { select_font(font, db) }),
        select_fallback: Box::new(move |c, used, db| if fallback_stop.reached() { None } else { crate::text_width::fallback(db, used, c) }),
    };
    usvg::Options {
        fontdb: fonts(),
        font_family,
        image_href_resolver,
        font_resolver,
        style_sheet: Some(String::from(NO_FILTERS)),
        ..Default::default()
    }
}

/// Style for every element that turns its filters off, before usvg builds
/// them: the shapes leave filters out (merman's drop shadows only resvg
/// would draw), and usvg builds each filter an element names, for each
/// element, however many it names (`filter="url(#a) url(#a) …"`, or blur()
/// and the like). Important, it wins over any of the SVG's own: usvg lets an
/// important declaration from this sheet, which it reads first, stand.
const NO_FILTERS: &str = "* { filter: none !important; }";

/// Reads `svg` (Mermaid's) with usvg, after `check_markup`; until `stop`.
fn read_svg(svg: &str, font_family: String, stop: &Stop) -> Result<usvg::Tree, String> {
    stop.check()?;
    // As `usvg::Tree::from_str`.
    let options = usvg::roxmltree::ParsingOptions { allow_dtd: true, ..Default::default() };
    let xml = usvg::roxmltree::Document::parse_with_options(svg, options).map_err(|e| e.to_string())?;
    check_markup(&xml, stop)?;
    stop.check()?;
    let decoded = Arc::new(AtomicUsize::new(0));
    let tree =
        usvg::Tree::from_xmltree(&xml, &svg_options(font_family, decoded.clone(), stop)).map_err(|e| e.to_string())?;
    // (Its text may be cut short.)
    stop.check()?;
    if decoded.load(Ordering::Relaxed) > MAX_PICTURE_DATA {
        return Err(String::from("diagram too large"));
    }
    Ok(tree)
}

/// Smallest and largest text size (diagram units: pixels at 100 %) a diagram
/// is drawn with. A diagram's own `%%{init: …}%%` line is untrusted, and a
/// huge size would only make a huge picture.
pub(crate) const MIN_FONT_SIZE: f32 = 4.0;
pub(crate) const MAX_FONT_SIZE: f32 = 128.0;

/// Largest text (diagram units) a merman diagram may draw: its titles are
/// up to twice its text size (journey, timeline), which may be as large as
/// `MAX_FONT_SIZE`.
pub(crate) const MAX_DRAWN_FONT_SIZE: f32 = 2.0 * MAX_FONT_SIZE;

/// The size of the largest text in `group`, as usvg resolved it.
fn largest_text(group: &usvg::Group) -> f32 {
    group
        .children()
        .iter()
        .map(|node| match node {
            usvg::Node::Group(group) => largest_text(group),
            usvg::Node::Text(text) => {
                text.chunks().iter().flat_map(|chunk| chunk.spans()).map(|span| span.font_size().get()).fold(0.0, f32::max)
            }
            _ => 0.0,
        })
        .fold(0.0, f32::max)
}

/// The size (pixels an em) of the largest formula merman drew in `svg`: each
/// is a viewport whose viewBox is in ems (0 when there is none).
pub(crate) fn largest_formula(svg: &str) -> f32 {
    if !svg.contains("merman-prepared-math-") {
        return 0.0;
    }
    let options = usvg::roxmltree::ParsingOptions { allow_dtd: true, ..Default::default() };
    let Ok(doc) = usvg::roxmltree::Document::parse_with_options(svg, options) else { return 0.0 };
    doc.descendants()
        .filter(|n| n.attribute("id").is_some_and(|id| id.starts_with("merman-prepared-math-")))
        .flat_map(|formula| formula.descendants().filter(|n| n.has_tag_name("svg")))
        .filter_map(|viewport| {
            let height: f32 = viewport.attribute("height")?.trim().parse().ok()?;
            let ems: f32 = viewport.attribute("viewBox")?.split([' ', ',']).filter(|v| !v.is_empty()).nth(3)?.parse().ok()?;
            (ems > 0.0).then(|| height / ems)
        })
        .fold(0.0, f32::max)
}

/// A CSS-like length from a diagram's init line (`18`, `"18"`, `"18px"`,
/// `"13.5pt"`) in diagram units, or `None` if it is not one.
fn font_size_units(value: &serde_json::Value) -> Option<f32> {
    let (number, factor) = match value {
        serde_json::Value::Number(number) => (number.as_f64()?, 1.0),
        serde_json::Value::String(text) => {
            let text = text.trim().to_ascii_lowercase();
            // A CSS point is 4/3 of a pixel.
            let (digits, factor) = match (text.strip_suffix("px"), text.strip_suffix("pt")) {
                (Some(digits), _) => (digits, 1.0),
                (_, Some(digits)) => (digits, 4.0 / 3.0),
                _ => (text.as_str(), 1.0),
            };
            (digits.trim().parse::<f64>().ok()?, factor)
        }
        _ => return None,
    };
    let units = (number * factor) as f32;
    units.is_finite().then_some(units).filter(|units| *units > 0.0)
}

/// The text size a diagram is drawn with, in diagram units (pixels at 100 %):
/// the one its own `%%{init: {'themeVariables': {'fontSize': '18px'}}}%%` line
/// gives, else `setting` (the user's, 0 for "automatic"), else `default` (the
/// theme's). Any size is kept within `MIN_FONT_SIZE` and `MAX_FONT_SIZE`.
///
/// mermaid-rs-renderer reads the init line but never applies it (upstream
/// issue 137), so it is done here. Other kinds of diagram may use this too.
pub(crate) fn effective_font_size(setting: f32, init: Option<&serde_json::Value>, default: f32) -> f32 {
    let own = init.and_then(|init| init.get("themeVariables")?.get("fontSize")).and_then(font_size_units);
    let size = match own {
        Some(size) => size,
        None if setting.is_finite() && setting > 0.0 => setting,
        None => default,
    };
    size.clamp(MIN_FONT_SIZE, MAX_FONT_SIZE)
}

/// A diagram read by usvg, with the text size it was drawn with (as
/// `effective_font_size` made it) and the colour (ARGB) it is drawn on, if
/// any.
struct Read {
    tree: usvg::Tree,
    font_size: f32,
    background: Option<u32>,
    /// When the steps after this one stop.
    stop: Stop,
}

/// The diagram's SVG from `renderer`, read by usvg; the limits on size and
/// layout time apply. `font_size` is the setting for `effective_font_size`;
/// `on_paper`, see `drawing`.
fn tree(
    renderer: Renderer,
    code: &str,
    theme_name: &str,
    font_size: f32,
    on_paper: bool,
    cancel: &RenderCancel,
) -> Result<Read, String> {
    if code.len() > MAX_SOURCE_BYTES || directive_nesting(code) > MAX_DIRECTIVE_NESTING {
        return Err(String::from("diagram too large"));
    }
    crate::text_width::with_scan_budget(|| match renderer {
        Renderer::Merman => {
            // The first call scans the system's fonts, which is not the
            // diagram's doing: before its time starts.
            fonts();
            // One deadline for merman and the steps after it.
            let deadline = crate::merman_svg::deadline();
            let stop = Stop::new(deadline, cancel);
            let read = (|| {
                let (svg, font_size, background) =
                    crate::merman_svg::svg_until(code, theme_name, font_size, on_paper, &cancel.control, deadline)?;
                let tree = svg_tree(&svg, String::from(FONT_FAMILY), &stop)?;
                // merman lays text and formulas out at the sizes a diagram's
                // `style` and `classDef` lines give, which no setting limits.
                if largest_text(tree.root()) > MAX_DRAWN_FONT_SIZE {
                    return Err(String::from("diagram too large"));
                }
                stop.check()?;
                if largest_formula(&svg) > MAX_DRAWN_FONT_SIZE {
                    return Err(String::from("diagram too large"));
                }
                Ok(Read { tree, font_size, background, stop: stop.clone() })
            })();
            stop.tell_out_of_time(&read, cancel);
            read
        }
        Renderer::Legacy => {
            // (Its layout is refused beforehand if it would be slow.)
            let stop = Stop::new(None, cancel);
            let (tree, font_size) = legacy_tree(code, theme_name, font_size, &stop)?;
            Ok(Read { tree, font_size, background: None, stop })
        }
    })
}

/// `tree` by mermaid-rs-renderer, its background drawn in the SVG.
fn legacy_tree(code: &str, theme_name: &str, font_size: f32, stop: &Stop) -> Result<(usvg::Tree, f32), String> {
    // The same steps as `render_with_options`, with a look at the diagram
    // between parsing and the layout, which cannot be interrupted.
    let parsed = parse_mermaid_strict(code).map_err(|e| e.to_string())?;
    if !layout_is_affordable(code, &parsed.graph) {
        return Err(String::from("diagram too large"));
    }
    let mut theme = theme(theme_name);
    theme.font_size = effective_font_size(font_size, parsed.init_config.as_ref(), theme.font_size);
    fonts(); // (Measures text with the bundled font from here on.)
    let layout_config = LayoutConfig::default();
    let layout = compute_layout(&parsed.graph, &theme, &layout_config);
    drop(parsed);
    let svg = render_svg(&layout, &theme, &layout_config);
    drop(layout);
    Ok((svg_tree(&svg, theme.font_family.clone(), stop)?, theme.font_size))
}

/// The deepest nesting of braces and brackets in any line the parser reads
/// as a directive (one starting `%%{`, in front matter too: its checks
/// read them all), counting an unclosed one to the end of its line. Text in
/// quotes and in comments is skipped as json5 skips it: a `{` in a font
/// name is no nesting, and a quote inside a comment starts no string.
fn directive_nesting(code: &str) -> usize {
    code.lines()
        .filter(|line| line.trim_start().starts_with("%%{"))
        .map(|line| {
            let (mut depth, mut deepest) = (0usize, 0usize);
            let mut chars = line.chars().peekable();
            while let Some(c) = chars.next() {
                match c {
                    '{' | '[' => {
                        depth += 1;
                        deepest = deepest.max(depth);
                    }
                    '}' | ']' => depth = depth.saturating_sub(1),
                    // A string, to its closing quote; `\` takes the next
                    // character (an escaped quote) with it.
                    '"' | '\'' => {
                        while let Some(s) = chars.next() {
                            if s == '\\' {
                                chars.next();
                            } else if s == c {
                                break;
                            }
                        }
                    }
                    '/' => match chars.peek() {
                        // A comment to the end of the line.
                        Some('/') => break,
                        // A comment to its `*/`.
                        Some('*') => {
                            chars.next();
                            let mut before = ' ';
                            for s in chars.by_ref() {
                                if before == '*' && s == '/' {
                                    break;
                                }
                                before = s;
                            }
                        }
                        _ => {}
                    },
                    _ => {}
                }
            }
            deepest
        })
        .max()
        .unwrap_or(0)
}

/// A diagram's SVG (Mermaid's, or one written in its manner, as
/// graphviz.rs does), read by usvg; the limits on the SVG apply, and `stop`.
pub(crate) fn svg_tree(svg: &str, font_family: String, stop: &Stop) -> Result<usvg::Tree, String> {
    if svg.len() > MAX_SVG_BYTES {
        return Err(String::from("diagram too large"));
    }
    read_svg(svg, font_family, stop)
}

/// The diagram as shapes for Qt (see `ffi::DiagramDrawing`). `font_size` is
/// the user's text size in diagram units (pixels at 100 %), 0 for the
/// theme's own; a diagram's own init line overrides it.
///
/// `on_paper`: for printing, where a dark diagram would waste ink, and the
/// caller passes the light theme for the dark one: a diagram that picks the
/// dark theme itself is drawn in Mermaid's default one too.
///
/// `cancel`: see `RenderCancel`.
pub fn drawing(
    code: &str,
    theme_name: &str,
    font_size: f32,
    on_paper: bool,
    cancel: &RenderCancel,
) -> Result<ffi::DiagramDrawing, String> {
    drawing_for(renderer(), code, theme_name, font_size, on_paper, cancel)
}

/// `drawing`, by `renderer`, not for paper.
#[cfg(test)]
pub(crate) fn drawing_by(
    renderer: Renderer,
    code: &str,
    theme_name: &str,
    font_size: f32,
) -> Result<ffi::DiagramDrawing, String> {
    drawing_for(renderer, code, theme_name, font_size, false, &RenderCancel::new())
}

/// `drawing`, by `renderer`.
fn drawing_for(
    renderer: Renderer,
    code: &str,
    theme_name: &str,
    font_size: f32,
    on_paper: bool,
    cancel: &RenderCancel,
) -> Result<ffi::DiagramDrawing, String> {
    let read = tree(renderer, code, theme_name, font_size, on_paper, cancel)?;
    draw(&read, cancel)
}

/// What `read` draws, as shapes for Qt, until its stop: past its deadline,
/// "too large" and out of time (see `RenderCancel::out_of_time`), as for
/// the steps before.
fn draw(read: &Read, cancel: &RenderCancel) -> Result<ffi::DiagramDrawing, String> {
    let drawing = drawing_on(&read.tree, read.background, &read.stop);
    read.stop.tell_out_of_time(&drawing, cancel);
    let mut drawing = drawing?;
    drawing.font_size = read.font_size;
    Ok(drawing)
}

/// What `tree` draws, as shapes for Qt; the limits on shapes apply. Its
/// text size is left to the caller (0: not known).
pub(crate) fn tree_drawing(tree: &usvg::Tree, stop: &Stop) -> Result<ffi::DiagramDrawing, String> {
    drawing_on(tree, None, stop)
}

/// `tree_drawing`, on a rectangle of `background` (ARGB) if there is one;
/// until `stop`.
fn drawing_on(tree: &usvg::Tree, background: Option<u32>, stop: &Stop) -> Result<ffi::DiagramDrawing, String> {
    stop.check()?;
    let (width, height) = (tree.size().width(), tree.size().height());
    let mut flat = Flattener::new(width, height, stop.clone());
    if let Some(color) = background
        && let Some(rect) = resvg::tiny_skia::Rect::from_xywh(0.0, 0.0, width, height)
    {
        let path = resvg::tiny_skia::PathBuilder::from_rect(rect);
        let mut shape = flat.shape(0, Some(&path), Transform::identity(), 1.0)?;
        shape.color = color;
        flat.drawing.shapes.push(shape);
    }
    flat.group(tree.root(), Transform::identity(), 1.0)?;
    stop.check()?;
    Ok(flat.drawing)
}

fn matrix(ts: Transform) -> [f32; 6] {
    [ts.sx, ts.ky, ts.kx, ts.sy, ts.tx, ts.ty]
}

fn argb(color: usvg::Color, opacity: f32) -> u32 {
    let alpha = (opacity.clamp(0.0, 1.0) * 255.0).round() as u32;
    (alpha << 24) | (u32::from(color.red) << 16) | (u32::from(color.green) << 8) | u32::from(color.blue)
}

/// Walks usvg's tree the way resvg draws it, collecting what it would draw.
/// Mermaid's SVG has paths, text, markers (all paths by now), gradients and
/// a data: picture, blend modes (the links of a Sankey diagram) and
/// rectangular clip paths (treemap labels); masks, filters and patterns
/// (which it does not use) are left out, their content drawn plainly or not
/// at all (patterns).
struct Flattener {
    drawing: ffi::DiagramDrawing,
    /// Gradients already added, by the paint server and opacity.
    gradients: HashMap<(usize, u32), i32>,
    /// Pictures already added, by a hash of their data; their pixels
    /// together, and how many times pictures are drawn.
    pictures: HashMap<u64, Vec<i32>>,
    picture_pixels: u64,
    picture_draws: usize,
    /// Of the innermost group that has one.
    blend: u8,
    /// The clip of the innermost clipped group, or -1.
    clip: i32,
    stop: Stop,
    /// Nodes seen, for checks of `stop`.
    nodes: usize,
}

impl Flattener {
    fn new(width: f32, height: f32, stop: Stop) -> Self {
        Flattener {
            drawing: ffi::DiagramDrawing {
                width,
                height,
                font_size: 0.0,
                verbs: Vec::new(),
                points: Vec::new(),
                shapes: Vec::new(),
                gradients: Vec::new(),
                pictures: Vec::new(),
                clips: Vec::new(),
            },
            gradients: HashMap::new(),
            pictures: HashMap::new(),
            picture_pixels: 0,
            picture_draws: 0,
            blend: 0,
            clip: -1,
            stop,
            nodes: 0,
        }
    }

    fn group(&mut self, group: &usvg::Group, transform: Transform, opacity: f32) -> Result<(), String> {
        let (blend, clip) = (self.blend, self.clip);
        if group.blend_mode() != usvg::BlendMode::Normal {
            self.blend = group.blend_mode() as u8;
        }
        // As resvg: the clip is in the group's coordinates (after its own
        // transform), and its content is drawn inside it.
        let result = match group.clip_path() {
            Some(clip_path) => self
                .clip(clip_path, transform.pre_concat(group.transform()))
                .and_then(|()| self.children(group, transform, opacity)),
            None => self.children(group, transform, opacity),
        };
        (self.blend, self.clip) = (blend, clip);
        result
    }

    /// Makes `clip_path` the clip, inside the current one. Only what merman
    /// writes is a clip here: one plain rectangle, or nothing (a rectangle
    /// of no size: all is cut away), neither moved nor clipped in turn.
    /// Anything else (which CSS could still make of it) is refused, not
    /// drawn some other way.
    fn clip(&mut self, clip_path: &usvg::ClipPath, transform: Transform) -> Result<(), String> {
        if clip_path.clip_path().is_some() || !clip_path.transform().is_identity() {
            return Err(String::from(MARKUP_ERROR));
        }
        let rect = match clip_path.root().children() {
            [] => [0.0; 4],
            [usvg::Node::Path(path)] if path.is_visible() => {
                let bounds = path.data().bounds();
                let corners = [
                    (bounds.left(), bounds.top()),
                    (bounds.right(), bounds.top()),
                    (bounds.right(), bounds.bottom()),
                    (bounds.left(), bounds.bottom()),
                ];
                // A rectangle is its bounds; any other outline is refused.
                let mut is_rect = path.data().points().len() <= 5;
                is_rect &= path.data().points().iter().all(|p| corners.contains(&(p.x, p.y)));
                if !is_rect {
                    return Err(String::from(MARKUP_ERROR));
                }
                [bounds.x(), bounds.y(), bounds.width(), bounds.height()]
            }
            _ => return Err(String::from(MARKUP_ERROR)),
        };
        if self.drawing.clips.len() >= MAX_SHAPES {
            return Err(String::from("diagram too large"));
        }
        self.drawing.clips.push(ffi::DiagramClip { rect, transform: matrix(transform), parent: self.clip });
        self.clip = self.drawing.clips.len() as i32 - 1;
        Ok(())
    }

    fn children(&mut self, group: &usvg::Group, transform: Transform, opacity: f32) -> Result<(), String> {
        let transform = transform.pre_concat(group.transform());
        // Group opacity and blending apply to each shape on its own: the
        // same where they do not overlap (Mermaid puts them on single shapes).
        let opacity = opacity * group.opacity().get();
        for node in group.children() {
            self.nodes += 1;
            if self.nodes % STOP_CHECK_INTERVAL == 0 {
                self.stop.check()?;
            }
            match node {
                usvg::Node::Group(child) => self.group(child, transform, opacity)?,
                usvg::Node::Path(path) => self.path(path, transform, opacity)?,
                usvg::Node::Image(image) => self.image(image, transform, opacity)?,
                usvg::Node::Text(text) => self.group(text.flattened(), transform, opacity)?,
            }
        }
        Ok(())
    }

    fn path(&mut self, path: &usvg::Path, transform: Transform, opacity: f32) -> Result<(), String> {
        if !path.is_visible() {
            return Ok(());
        }
        if path.paint_order() == usvg::PaintOrder::FillAndStroke {
            self.fill(path, transform, opacity)?;
            self.stroke(path, transform, opacity)
        } else {
            self.stroke(path, transform, opacity)?;
            self.fill(path, transform, opacity)
        }
    }

    fn fill(&mut self, path: &usvg::Path, transform: Transform, opacity: f32) -> Result<(), String> {
        let Some(fill) = path.fill() else { return Ok(()) };
        // As resvg: horizontal and vertical lines are not filled.
        let bounds = path.data().bounds();
        if bounds.width() == 0.0 || bounds.height() == 0.0 {
            return Ok(());
        }
        let Some((color, gradient)) = self.paint(fill.paint(), fill.opacity().get()) else { return Ok(()) };
        let mut shape = self.shape(0, Some(path.data()), transform, opacity)?;
        shape.color = color;
        shape.gradient = gradient;
        shape.even_odd = fill.rule() == usvg::FillRule::EvenOdd;
        self.drawing.shapes.push(shape);
        Ok(())
    }

    fn stroke(&mut self, path: &usvg::Path, transform: Transform, opacity: f32) -> Result<(), String> {
        let Some(stroke) = path.stroke() else { return Ok(()) };
        let Some((color, gradient)) = self.paint(stroke.paint(), stroke.opacity().get()) else { return Ok(()) };
        let mut shape = self.shape(1, Some(path.data()), transform, opacity)?;
        shape.color = color;
        shape.gradient = gradient;
        shape.width = stroke.width().get();
        shape.cap = match stroke.linecap() {
            usvg::LineCap::Butt => 0,
            usvg::LineCap::Round => 1,
            usvg::LineCap::Square => 2,
        };
        shape.join = match stroke.linejoin() {
            usvg::LineJoin::Miter | usvg::LineJoin::MiterClip => 0,
            usvg::LineJoin::Round => 1,
            usvg::LineJoin::Bevel => 2,
        };
        shape.miter_limit = stroke.miterlimit().get();
        if let Some(dashes) = stroke.dasharray() {
            shape.dashes = dashes.to_vec();
            shape.dash_offset = stroke.dashoffset();
        }
        self.drawing.shapes.push(shape);
        Ok(())
    }

    fn image(&mut self, image: &usvg::Image, transform: Transform, opacity: f32) -> Result<(), String> {
        if !image.is_visible() {
            return Ok(());
        }
        self.picture_draws += 1;
        if self.picture_draws > MAX_PICTURE_DRAWS {
            return Err(String::from("diagram too large"));
        }
        let data = match image.kind() {
            // (Not read: see `svg_options`.)
            usvg::ImageKind::SVG(_) => return Ok(()),
            usvg::ImageKind::PNG(data)
            | usvg::ImageKind::JPEG(data)
            | usvg::ImageKind::GIF(data)
            | usvg::ImageKind::WEBP(data) => data,
        };
        let size = image.size();
        let Some(index) = self.picture(data, size.width(), size.height())? else {
            return Ok(()); // (Not a picture usvg could size: it would skip it too.)
        };
        // Drawn over the picture's box (usvg sizes the same data the same:
        // its pixels), this use's size from it.
        let picture = &self.drawing.pictures[index as usize];
        let transform = transform.pre_scale(size.width() / picture.width, size.height() / picture.height);
        let mut shape = self.shape(2, None, transform, opacity)?;
        shape.picture = index;
        self.drawing.shapes.push(shape);
        Ok(())
    }

    /// The index of a picture with `data` (each use of the same one shares
    /// it, as usvg reads a copy for each), added at `width` x `height` if it
    /// is new; an error past the limits on pictures.
    fn picture(&mut self, data: &[u8], width: f32, height: f32) -> Result<Option<i32>, String> {
        use std::hash::{Hash, Hasher};
        let mut hasher = std::collections::hash_map::DefaultHasher::new();
        data.hash(&mut hasher);
        let key = hasher.finish();
        if let Some(found) = self.pictures.get(&key).and_then(|same| {
            same.iter().copied().find(|&i| self.drawing.pictures[i as usize].data.as_slice() == data)
        }) {
            return Ok(Some(found));
        }
        let Ok(pixels) = imagesize::blob_size(data) else { return Ok(None) };
        if !(width > 0.0 && height > 0.0) {
            return Ok(None);
        }
        self.picture_pixels += pixels.width as u64 * pixels.height as u64;
        if self.drawing.pictures.len() >= MAX_PICTURES || self.picture_pixels > MAX_PICTURE_PIXELS {
            return Err(String::from("diagram too large"));
        }
        let index = self.drawing.pictures.len() as i32;
        self.drawing.pictures.push(ffi::DiagramPicture { data: data.to_vec(), width, height });
        self.pictures.entry(key).or_default().push(index);
        Ok(Some(index))
    }

    /// The color, or the gradient, to paint with; none for a pattern.
    fn paint(&mut self, paint: &usvg::Paint, opacity: f32) -> Option<(u32, i32)> {
        let (base, radial, geometry, key) = match paint {
            usvg::Paint::Color(color) => return Some((argb(*color, opacity), -1)),
            usvg::Paint::Pattern(_) => return None,
            usvg::Paint::LinearGradient(g) => {
                (&**g as &usvg::BaseGradient, false, [g.x1(), g.y1(), g.x2(), g.y2(), 0.0, 0.0], Arc::as_ptr(g) as usize)
            }
            usvg::Paint::RadialGradient(g) => (
                &**g as &usvg::BaseGradient,
                true,
                [g.cx(), g.cy(), g.r().get(), g.fx(), g.fy(), g.fr().get()],
                Arc::as_ptr(g) as usize,
            ),
        };
        let key = (key, opacity.to_bits());
        if let Some(&index) = self.gradients.get(&key) {
            return Some((0, index));
        }
        let index = self.drawing.gradients.len() as i32;
        self.drawing.gradients.push(ffi::DiagramGradient {
            radial,
            geometry,
            transform: matrix(base.transform()),
            spread: match base.spread_method() {
                usvg::SpreadMethod::Pad => 0,
                usvg::SpreadMethod::Reflect => 1,
                usvg::SpreadMethod::Repeat => 2,
            },
            offsets: base.stops().iter().map(|stop| stop.offset().get()).collect(),
            colors: base.stops().iter().map(|stop| argb(stop.color(), stop.opacity().get() * opacity)).collect(),
        });
        self.gradients.insert(key, index);
        Some((0, index))
    }

    /// A shape of `kind` with `data`'s outline (if any) added to the drawing.
    fn shape(
        &mut self,
        kind: u8,
        data: Option<&resvg::tiny_skia::Path>,
        transform: Transform,
        opacity: f32,
    ) -> Result<ffi::DiagramShape, String> {
        let verbs = &mut self.drawing.verbs;
        let points = &mut self.drawing.points;
        for segment in data.into_iter().flat_map(|data| data.segments()) {
            match segment {
                PathSegment::MoveTo(p) => {
                    verbs.push(0);
                    points.extend([p.x, p.y]);
                }
                PathSegment::LineTo(p) => {
                    verbs.push(1);
                    points.extend([p.x, p.y]);
                }
                PathSegment::QuadTo(p1, p) => {
                    verbs.push(2);
                    points.extend([p1.x, p1.y, p.x, p.y]);
                }
                PathSegment::CubicTo(p1, p2, p) => {
                    verbs.push(3);
                    points.extend([p1.x, p1.y, p2.x, p2.y, p.x, p.y]);
                }
                PathSegment::Close => verbs.push(4),
            }
        }
        if points.len() > MAX_POINT_FLOATS || self.drawing.shapes.len() >= MAX_SHAPES {
            return Err(String::from("diagram too large"));
        }
        Ok(ffi::DiagramShape {
            kind,
            verbs_end: verbs.len() as u32,
            points_end: points.len() as u32,
            transform: matrix(transform),
            color: 0,
            gradient: -1,
            opacity,
            blend: self.blend,
            even_odd: false,
            width: 0.0,
            cap: 0,
            join: 0,
            miter_limit: 4.0,
            dashes: Vec::new(),
            dash_offset: 0.0,
            picture: -1,
            clip: self.clip,
        })
    }
}
#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    /// `super::read_svg`, never stopped.
    fn read_svg(svg: &str, font_family: String) -> Result<usvg::Tree, String> {
        super::read_svg(svg, font_family, &Stop::default())
    }

    /// Diagram text is measured and drawn in the bundled Selawik on every
    /// system, whatever fonts are installed, in every theme.
    #[test]
    fn diagrams_use_the_bundled_font() {
        let db = fonts();
        for name in ["auto", "modern", "default", "dark", "forest", "neutral", "unknown"] {
            let family = theme(name).font_family;
            assert!(family.starts_with("Selawik, "), "{name}: {family}");
        }
        // merman's text is in the same family list.
        assert_eq!(theme("auto").font_family, FONT_FAMILY);
        // Found by name in every weight, and it is the bundled file, not a
        // system font of the same name.
        for weight in [fontdb::Weight::NORMAL, fontdb::Weight::SEMIBOLD, fontdb::Weight::BOLD] {
            let families = [fontdb::Family::Name(BUNDLED_FAMILY)];
            let id = db.query(&fontdb::Query { families: &families, weight, ..Default::default() }).expect("Selawik");
            let face = db.face(id).expect("face");
            assert_eq!(face.weight, weight);
            assert!(matches!(face.source, fontdb::Source::Binary(_)));
        }
        // Measured with it: Selawik's own advance widths (as Qt measures them
        // in test_theme's textFontIsBundledSelawikAtAFixedSize).
        let width = mermaid_rs_renderer::measure_text_width("Visual Notepad", 100.0, &theme("auto").font_family);
        assert_eq!(width.map(f32::round), Some(SELAWIK_SAMPLE_WIDTH));
    }

    /// "Visual Notepad" in Selawik at 100 pixels, rounded.
    pub(crate) const SELAWIK_SAMPLE_WIDTH: f32 = 676.0;

    #[test]
    fn deeply_nested_settings_are_refused_without_recursing() {
        // 3 to 12 KB; the parser's json5 overflowed a 1 MB stack on them,
        // aborting the app. (This thread's stack is smaller still.)
        let deep = |open: &str, close: &str, depth: usize| {
            format!("%%{{init: {}1{} }}%%\nflowchart TD\n a-->b", open.repeat(depth), close.repeat(depth))
        };
        for renderer in RENDERERS {
            let refused = std::thread::Builder::new()
                .stack_size(256 * 1024)
                .spawn(move || {
                    [deep("{a:", "}", 3000), deep("[", "]", 3000), format!("%%{{init: {} }}%%\nflowchart TD\n a-->b", "[".repeat(3000))]
                        .iter()
                        .map(|code| super::drawing_by(renderer, code, "auto", 0.0).err())
                        .collect::<Vec<_>>()
                })
                .unwrap()
                .join()
                .unwrap();
            for error in refused {
                assert_eq!(error.as_deref(), Some("diagram too large"), "{renderer:?}");
            }
            // Settings nested as deep as allowed are read as before.
            let nested = deep("{a:", "}", MAX_DIRECTIVE_NESTING - 2);
            assert_eq!(directive_nesting(&nested), MAX_DIRECTIVE_NESTING - 1);
            assert!(super::drawing_by(renderer, &nested, "auto", 0.0).is_ok(), "{renderer:?}");
            let sized = "%%{init: {'themeVariables': {'fontSize': '18px'}}}%%\nflowchart TD\n a-->b";
            assert!(super::drawing_by(renderer, sized, "auto", 0.0).is_ok(), "{renderer:?}");
        }
    }

    #[test]
    fn braces_inside_quoted_text_do_not_count_as_nesting() {
        // Text in a string is not nesting: a long run of `{` in a font name
        // is no reason to refuse the diagram, and `}` in one must not hide
        // the real nesting after it.
        let braces = "{".repeat(100);
        let quoted = format!("%%{{init: {{'themeVariables': {{'fontFamily': \"{braces}\"}}}}}}%%\nflowchart TD\n a-->b");
        assert_eq!(directive_nesting(&quoted), 3);
        for renderer in RENDERERS {
            assert!(super::drawing_by(renderer, &quoted, "auto", 0.0).is_ok(), "{renderer:?}");
        }
        let single = format!("%%{{init: {{'fontFamily': '{braces}\\'{braces}'}}}}%%");
        assert_eq!(directive_nesting(&single), 2);
        let closers = format!("%%{{init: {{a: '}}}}}}}}', b: {}1{} }}}}%%", "[".repeat(100), "]".repeat(100));
        assert_eq!(directive_nesting(&closers), 102);
        // A quote in a comment is no string: the nesting after it still counts.
        let commented = format!("%%{{init: /* ' */ {}1{} }}%%", "[".repeat(3000), "]".repeat(3000));
        assert_eq!(directive_nesting(&commented), 3001);
        let line_comment = format!("%%{{init: {{a: 1, // it's\n}} }}%%\n%%{{init: {}1 }}%%", "[".repeat(80));
        assert_eq!(directive_nesting(&line_comment), 81);
    }

    /// A diagram by mermaid-rs-renderer at the theme's own text size, as
    /// before there was a setting. (Its SVG carries a diagram's text as
    /// written in places, which the tests of the SVG check use.)
    fn drawing(code: &str, theme_name: &str) -> Result<ffi::DiagramDrawing, String> {
        super::drawing_by(Renderer::Legacy, code, theme_name, 0.0)
    }

    /// A render called off from another thread stops soon, as "cancelled":
    /// merman checks for it as it works. One called off before it starts
    /// does nothing.
    #[test]
    fn a_render_called_off_stops_soon() {
        let mut code = String::from("flowchart TD\n");
        for i in 0..300 {
            code.push_str(&format!("N{i}[Step {i}] -->|go {i}| N{}\n", i + 1));
        }
        // (Processor time of the rendering thread: what it did.)
        let timed = |cancel: &RenderCancel, after: Option<std::time::Duration>| {
            std::thread::scope(|scope| {
                let worker = scope.spawn(|| {
                    let start = crate::cpu_time::Instant::now();
                    let result = drawing_for(Renderer::Merman, &code, "auto", 0.0, false, cancel).map(|_| ());
                    (result, start.elapsed())
                });
                if let Some(after) = after {
                    std::thread::sleep(after);
                    cancel.cancel();
                }
                worker.join().unwrap()
            })
        };
        let (whole, full) = timed(&RenderCancel::new(), None);
        assert!(whole.is_ok());
        // (On a busy machine this thread can sleep far longer than it asked
        // for: the quickest of a few.)
        let mut partway = full;
        for _ in 0..5 {
            let (stopped, spent) = timed(&RenderCancel::new(), Some(std::time::Duration::from_millis(20)));
            partway = partway.min(spent);
            if partway < full / 2 {
                assert_eq!(stopped, Err(String::from("cancelled")));
                break;
            }
        }
        eprintln!("whole {full:?}, called off after {partway:?}");
        assert!(partway < full / 2, "{partway:?} of {full:?}");
        let before = RenderCancel::new();
        before.cancel();
        let start = crate::cpu_time::Instant::now();
        assert_eq!(drawing_for(Renderer::Merman, &code, "auto", 0.0, false, &before).err().as_deref(), Some("cancelled"));
        assert!(start.elapsed().as_millis() < 50, "{:?}", start.elapsed());
    }

    /// The steps after merman (reading its SVG, the checks, usvg's tree and
    /// the shapes) stop when the render is called off, and at merman's
    /// deadline, which covers them too. A 3000-task journey: merman just
    /// finished it in time (1.4 s, optimized), and the rest took 0.9 s more
    /// to refuse its 2.9 MB SVG.
    #[test]
    fn the_steps_after_merman_stop_in_time() {
        use crate::merman_svg::{DEADLINE, TEST_DEADLINE};
        use std::time::{Duration, Instant};
        let journey = (0..3000).fold(String::from("journey\n title T\n section S\n"), |code, i| code + &format!(" Task {i}: 3: Me\n"));
        let (svg, ..) = crate::merman_svg::svg(&journey, "auto", 0.0).expect("merman's SVG");
        // (Processor time of the working thread: what it did; and how long
        // it took, to stop it partway.)
        let after = |stop: &Stop, cancel: Option<(&RenderCancel, Duration)>| {
            std::thread::scope(|scope| {
                let worker = scope.spawn(|| {
                    let start = crate::cpu_time::Instant::now();
                    let result = svg_tree(&svg, String::from(FONT_FAMILY), stop).and_then(|tree| drawing_on(&tree, None, stop));
                    (result.map(|_| ()), start.elapsed())
                });
                if let Some((cancel, after)) = cancel {
                    std::thread::sleep(after);
                    cancel.cancel();
                }
                worker.join().unwrap()
            })
        };
        let (_, whole) = after(&Stop::default(), None);
        eprintln!("after merman: {whole:?}");
        // Stopped `at` from the start (by the clock: by then the thread has
        // worked no longer than that), it does at most half the work more:
        // usvg's tree, but for its text, is built in one go.
        for at in [Duration::from_millis(20), whole / 4, whole / 2] {
            let cancel = RenderCancel::new();
            let (result, partway) = after(&Stop::new(None, &cancel), Some((&cancel, at)));
            eprintln!("called off at {at:?}: {result:?} after {partway:?}");
            assert_eq!(result, Err(String::from("cancelled")), "at {at:?}");
            assert!(partway < at + whole / 2, "{partway:?} of {whole:?}, called off at {at:?}");
            let (result, partway) = after(&Stop { deadline: Some(Instant::now() + at), cancel: None }, None);
            eprintln!("deadline at {at:?}: {result:?} after {partway:?}");
            assert_eq!(result, Err(String::from("diagram too large")), "at {at:?}");
            assert!(partway < at + whole / 2, "{partway:?} of {whole:?}, deadline at {at:?}");
        }
        // The whole render, with the app's deadline, ends close to it.
        let (result, took) = std::thread::spawn(move || {
            TEST_DEADLINE.set(Some(DEADLINE));
            let start = crate::cpu_time::Instant::now();
            let result = drawing_by(Renderer::Merman, &journey, "auto", 0.0).map(|_| ());
            (result, start.elapsed())
        })
        .join()
        .unwrap();
        eprintln!("with the deadline: {result:?} in {took:?}");
        // (A fast machine draws it in time; a slower one refuses it. Either
        // way it ends close to the deadline.)
        assert!(matches!(&result, Ok(())) || result == Err(String::from("diagram too large")), "{result:?}");
        assert!(took < DEADLINE + whole / 2, "{took:?}");
    }

    thread_local! {
        /// The one-time setup a render on this thread asked for, in order:
        /// `fonts` and the `deadline` it is to be done by.
        pub(crate) static CALLS: std::cell::RefCell<Vec<&'static str>> = const { std::cell::RefCell::new(Vec::new()) };
    }

    /// The fonts are in before a render's time starts: the first call scans
    /// the system's (behind a lock every first render waits at), which a
    /// busy machine made take longer than the diagram itself (a timeline of
    /// 344 ms refused at 1.55 s).
    #[test]
    fn the_time_starts_once_the_fonts_are_in() {
        for renderer in [Renderer::Merman, Renderer::Legacy] {
            CALLS.with_borrow_mut(Vec::clear);
            assert!(drawing_by(renderer, "flowchart TD\nA --> B\n", "auto", 0.0).is_ok());
            let calls = CALLS.take();
            let fonts = calls.iter().position(|&call| call == "fonts");
            assert!(fonts.is_some(), "{renderer:?}: {calls:?}");
            if let Some(deadline) = calls.iter().position(|&call| call == "deadline") {
                assert!(fonts < Some(deadline), "{renderer:?}: {calls:?}");
            }
        }
    }

    /// A render refused at its deadline says so (the app tries it again
    /// later); one refused for its size does not, nor one drawn.
    #[test]
    fn running_out_of_time_is_told_apart() {
        use crate::merman_svg::{DEADLINE, TEST_DEADLINE};
        let outcome = |code: String, allowed: std::time::Duration| {
            std::thread::spawn(move || {
                TEST_DEADLINE.set(Some(allowed));
                let cancel = RenderCancel::new();
                let result = drawing_for(Renderer::Merman, &code, "auto", 0.0, false, &cancel).map(|_| ());
                (result, cancel.out_of_time())
            })
            .join()
            .unwrap()
        };
        let too_large = Err(String::from("diagram too large"));
        assert_eq!(outcome(chain(30, 2), std::time::Duration::from_millis(1)), (too_large.clone(), true));
        // (Drawn: with time to spare, so a busy machine can't fail it; the
        // deadline is wall-clock.)
        assert_eq!(outcome(chain(30, 2), std::time::Duration::from_secs(60)), (Ok(()), false));
        assert_eq!(outcome("flowchart TD\nA --> B\nstyle B font-size:100000px\n".to_owned(), DEADLINE), (too_large.clone(), false));
        assert_eq!(outcome(format!("flowchart TD\n%% {}\nA --> B\n", "x".repeat(MAX_SOURCE_BYTES)), DEADLINE), (too_large, false));
    }

    /// Running out of time while the shapes are made (the last step, at the
    /// same deadline) says so too.
    #[test]
    fn running_out_of_time_drawing_the_shapes_is_told_apart() {
        let tree = svg_tree(&svg_of("<rect width='9' height='9' fill='red'/>"), String::from("sans-serif"), &Stop::default())
            .expect("read");
        let cancel = RenderCancel::new();
        let read = Read {
            tree,
            font_size: 14.0,
            background: None,
            stop: Stop { deadline: Some(std::time::Instant::now()), cancel: Some(cancel.control.clone()) },
        };
        assert_eq!(draw(&read, &cancel).err().as_deref(), Some("diagram too large"));
        assert!(cancel.out_of_time());
        // Before the deadline, drawn, and not out of time.
        let cancel = RenderCancel::new();
        let read = Read { stop: Stop::new(None, &cancel), ..read };
        assert!(draw(&read, &cancel).is_ok());
        assert!(!cancel.out_of_time());
    }

    #[test]
    fn the_setting_names_a_renderer() {
        for (name, renderer) in [
            ("merman", Renderer::Merman),
            ("", Renderer::Merman),
            ("anything", Renderer::Merman),
            ("legacy", Renderer::Legacy),
            (" Legacy ", Renderer::Legacy),
        ] {
            assert_eq!(Renderer::named(name), renderer, "{name:?}");
        }
        // merman by default.
        assert_eq!(renderer(), Renderer::Merman);
    }

    /// Both renderers, for the tests that hold for either.
    pub(crate) const RENDERERS: [Renderer; 2] = [Renderer::Legacy, Renderer::Merman];

    use resvg::tiny_skia::{
        Color, FillRule, GradientStop, LinearGradient, Mask, Paint, PathBuilder, Pixmap, Point, RadialGradient, Shader,
        SpreadMode, Stroke, StrokeDash,
    };

    fn transform(m: [f32; 6]) -> Transform {
        Transform::from_row(m[0], m[1], m[2], m[3], m[4], m[5])
    }

    fn color(argb: u32, opacity: f32) -> Color {
        let alpha = ((argb >> 24) as f32 / 255.0) * opacity;
        Color::from_rgba8((argb >> 16) as u8, (argb >> 8) as u8, argb as u8, (alpha * 255.0).round() as u8)
    }

    /// Draws a drawing as the GUI does (DiagramDrawing.cpp), with tiny-skia,
    /// to compare it with resvg's own picture. Pictures are left out.
    pub(crate) fn paint_drawing(d: &ffi::DiagramDrawing, scale: f32) -> Pixmap {
        let mut pixmap =
            Pixmap::new((d.width * scale).ceil().max(1.0) as u32, (d.height * scale).ceil().max(1.0) as u32).unwrap();
        let (mut verb, mut point) = (0usize, 0usize);
        // Each clip's mask, made when first used: its rectangle, inside its
        // parents' (antialiased, as resvg draws a clip path).
        let mut masks: HashMap<i32, Mask> = HashMap::new();
        let (width, height) = (pixmap.width(), pixmap.height());
        let mask_of = |index: i32| -> Mask {
            let mut mask = Mask::new(width, height).unwrap();
            let mut clip = index;
            let mut first = true;
            while clip >= 0 {
                let c = &d.clips[clip as usize];
                assert!(c.parent < clip, "a clip's parent comes first");
                let ts = Transform::from_scale(scale, scale).pre_concat(transform(c.transform));
                match resvg::tiny_skia::Rect::from_xywh(c.rect[0], c.rect[1], c.rect[2], c.rect[3]) {
                    Some(rect) => {
                        let path = PathBuilder::from_rect(rect);
                        if first {
                            mask.fill_path(&path, FillRule::Winding, true, ts);
                        } else {
                            mask.intersect_path(&path, FillRule::Winding, true, ts);
                        }
                    }
                    None => mask.clear(),
                }
                first = false;
                clip = c.parent;
            }
            mask
        };
        for shape in &d.shapes {
            if shape.clip >= 0 && !masks.contains_key(&shape.clip) {
                masks.insert(shape.clip, mask_of(shape.clip));
            }
            let mask = masks.get(&shape.clip);
            let mut builder = PathBuilder::new();
            let p = |i: usize| (d.points[i], d.points[i + 1]);
            while verb < shape.verbs_end as usize {
                match d.verbs[verb] {
                    0 => {
                        let (x, y) = p(point);
                        builder.move_to(x, y);
                        point += 2;
                    }
                    1 => {
                        let (x, y) = p(point);
                        builder.line_to(x, y);
                        point += 2;
                    }
                    2 => {
                        let ((x1, y1), (x, y)) = (p(point), p(point + 2));
                        builder.quad_to(x1, y1, x, y);
                        point += 4;
                    }
                    3 => {
                        let ((x1, y1), (x2, y2), (x, y)) = (p(point), p(point + 2), p(point + 4));
                        builder.cubic_to(x1, y1, x2, y2, x, y);
                        point += 6;
                    }
                    _ => builder.close(),
                }
                verb += 1;
            }
            assert_eq!(point, shape.points_end as usize);
            let Some(path) = builder.finish() else { continue };
            let blend_mode = match shape.blend {
                1 => resvg::tiny_skia::BlendMode::Multiply,
                2 => resvg::tiny_skia::BlendMode::Screen,
                3 => resvg::tiny_skia::BlendMode::Overlay,
                4 => resvg::tiny_skia::BlendMode::Darken,
                5 => resvg::tiny_skia::BlendMode::Lighten,
                6 => resvg::tiny_skia::BlendMode::ColorDodge,
                7 => resvg::tiny_skia::BlendMode::ColorBurn,
                8 => resvg::tiny_skia::BlendMode::HardLight,
                9 => resvg::tiny_skia::BlendMode::SoftLight,
                10 => resvg::tiny_skia::BlendMode::Difference,
                11 => resvg::tiny_skia::BlendMode::Exclusion,
                _ => resvg::tiny_skia::BlendMode::SourceOver,
            };
            let mut paint = Paint { blend_mode, ..Paint::default() };
            if shape.gradient >= 0 {
                let g = &d.gradients[shape.gradient as usize];
                let stops = g.offsets.iter().zip(&g.colors).map(|(&o, &c)| GradientStop::new(o, color(c, shape.opacity))).collect();
                let spread = [SpreadMode::Pad, SpreadMode::Reflect, SpreadMode::Repeat][g.spread as usize];
                let geometry = g.geometry;
                paint.shader = if g.radial {
                    RadialGradient::new(
                        Point::from_xy(geometry[3], geometry[4]),
                        geometry[5],
                        Point::from_xy(geometry[0], geometry[1]),
                        geometry[2],
                        stops,
                        spread,
                        transform(g.transform),
                    )
                } else {
                    LinearGradient::new(
                        Point::from_xy(geometry[0], geometry[1]),
                        Point::from_xy(geometry[2], geometry[3]),
                        stops,
                        spread,
                        transform(g.transform),
                    )
                }
                .unwrap_or(Shader::SolidColor(Color::TRANSPARENT));
            } else {
                paint.set_color(color(shape.color, shape.opacity));
            }
            let ts = Transform::from_scale(scale, scale).pre_concat(transform(shape.transform));
            match shape.kind {
                0 => {
                    let rule = if shape.even_odd { FillRule::EvenOdd } else { FillRule::Winding };
                    pixmap.fill_path(&path, &paint, rule, ts, mask);
                }
                1 => {
                    let stroke = Stroke {
                        width: shape.width,
                        miter_limit: shape.miter_limit,
                        line_cap: [resvg::tiny_skia::LineCap::Butt, resvg::tiny_skia::LineCap::Round, resvg::tiny_skia::LineCap::Square]
                            [shape.cap as usize],
                        line_join: [resvg::tiny_skia::LineJoin::Miter, resvg::tiny_skia::LineJoin::Round, resvg::tiny_skia::LineJoin::Bevel]
                            [shape.join as usize],
                        dash: StrokeDash::new(shape.dashes.clone(), shape.dash_offset),
                    };
                    pixmap.stroke_path(&path, &paint, &stroke, ts, mask);
                }
                _ => {}
            }
        }
        pixmap
    }

    /// resvg's picture of a diagram, as the app drew diagrams before, on its
    /// background.
    fn raster(renderer: Renderer, code: &str, theme_name: &str, scale: f32) -> Pixmap {
        let read = super::tree(renderer, code, theme_name, 0.0, false, &RenderCancel::new()).expect("render");
        let size = read.tree.size();
        let mut pixmap =
            Pixmap::new((size.width() * scale).ceil() as u32, (size.height() * scale).ceil() as u32).expect("pixmap");
        if let Some(background) = read.background {
            let rect = resvg::tiny_skia::Rect::from_xywh(0.0, 0.0, size.width(), size.height()).expect("rect");
            let mut paint = Paint::default();
            paint.set_color(color(background, 1.0));
            pixmap.fill_rect(rect, &paint, Transform::from_scale(scale, scale), None);
        }
        resvg::render(&read.tree, Transform::from_scale(scale, scale), &mut pixmap.as_mut());
        pixmap
    }

    /// The share of pixels that differ by more than a quarter in any channel.
    fn difference(a: &Pixmap, b: &Pixmap) -> f64 {
        assert_eq!((a.width(), a.height()), (b.width(), b.height()));
        let differ = a
            .data()
            .chunks_exact(4)
            .zip(b.data().chunks_exact(4))
            .filter(|(p, q)| p.iter().zip(q.iter()).any(|(x, y)| x.abs_diff(*y) > 64))
            .count();
        differ as f64 / f64::from(a.width() * a.height())
    }

    /// One diagram of each kind Mermaid has, small.
    pub(crate) const KINDS: &[(&str, &str)] = &[
        ("flowchart", "flowchart TD\n  A[Start] --> B{Is it?}\n  B -->|Yes| C[OK]\n  C --> D[Rethink]\n  D --> B\n  B ---->|No| E((End))\n  E -.-> F>flag]\n  F ==> G[(Database)]\n"),
        ("sequence", "sequenceDiagram\n  participant Alice\n  participant Bob\n  Alice->>Bob: Hello Bob\n  Bob-->>Alice: Fine!\n  Note over Alice,Bob: A note\n  loop Every minute\n    Alice-)Bob: ping\n  end\n  alt ok\n    Bob->>Alice: yes\n  else no\n    Bob-xAlice: no\n  end\n"),
        ("class", "classDiagram\n  Animal <|-- Duck\n  Animal : +int age\n  class Duck{\n    +String beakColor\n    +swim()\n  }\n  Duck ..> Fish : eats\n  Duck *-- Egg\n  Duck o-- Pond\n"),
        ("state", "stateDiagram-v2\n  [*] --> Still\n  Still --> Moving\n  Moving --> Crash\n  Crash --> [*]\n  state Moving {\n    [*] --> Slow\n    Slow --> Fast\n  }\n"),
        ("er", "erDiagram\n  CUSTOMER ||--o{ ORDER : places\n  ORDER ||--|{ LINE-ITEM : contains\n  CUSTOMER {\n    string name\n    string custNumber PK\n  }\n"),
        ("gantt", "gantt\n  title A Gantt Diagram\n  dateFormat YYYY-MM-DD\n  section Section\n  A task :a1, 2014-01-01, 30d\n  Another task :after a1, 20d\n"),
        ("pie", "pie title Pets\n  \"Dogs\" : 386\n  \"Cats\" : 85\n  \"Rats\" : 15\n"),
        ("journey", "journey\n  title My day\n  section Work\n    Make tea: 5: Me\n    Do work: 1: Me, Cat\n"),
        ("mindmap", "mindmap\n  root((mindmap))\n    Origins\n      Long history\n    Tools\n      Pen and paper\n"),
        ("git", "gitGraph\n  commit\n  branch develop\n  checkout develop\n  commit\n  checkout main\n  merge develop\n"),
        ("timeline", "timeline\n  title History\n  2002 : LinkedIn\n  2004 : Facebook : Google\n"),
        ("quadrant", "quadrantChart\n  title Reach\n  x-axis Low --> High\n  y-axis Low --> High\n  quadrant-1 Expand\n  Campaign A: [0.3, 0.6]\n"),
        ("xychart", "xychart-beta\n  title \"Sales\"\n  x-axis [jan, feb, mar]\n  y-axis \"Revenue\" 4000 --> 11000\n  bar [5000, 6000, 7500]\n  line [5000, 6000, 7500]\n"),
        ("sankey", "sankey-beta\nA,B,10\nA,C,5\nB,D,7\n"),
        ("requirement", "requirementDiagram\n  requirement r {\n    id: 1\n    text: the text.\n    risk: high\n    verifymethod: test\n  }\n  element e {\n    type: simulation\n  }\n  e - satisfies -> r\n"),
        ("block", "block-beta\n  columns 3\n  a b c\n  d[\"A wide one\"]:2 e\n"),
        ("packet", "packet-beta\n  0-15: \"Source Port\"\n  16-31: \"Destination Port\"\n"),
        ("architecture", "architecture-beta\n  group api(cloud)[API]\n  service db(database)[Database] in api\n  service server(server)[Server] in api\n  db:L -- R:server\n"),
    ];

    #[test]
    fn renders_flowchart() {
        for renderer in RENDERERS {
            let d = drawing_by(renderer, "flowchart LR; A-->B", "auto", 0.0).expect("render");
            assert!(d.width > 0.0 && d.height > 0.0);
            assert!(d.shapes.iter().any(|s| s.kind == 0) && d.shapes.iter().any(|s| s.kind == 1));
            assert_eq!(d.shapes.last().unwrap().points_end as usize, d.points.len());
            assert_eq!(d.shapes.last().unwrap().verbs_end as usize, d.verbs.len());
        }
    }

    /// The shapes draw what resvg drew (the app's diagrams until they were
    /// handed over as shapes), for every kind of diagram and theme.
    #[test]
    fn shapes_draw_what_resvg_drew() {
        for renderer in RENDERERS {
            for theme in ["auto", "dark", "forest"] {
                for &(name, code) in KINDS {
                    let d = drawing_by(renderer, code, theme, 0.0).unwrap_or_else(|e| panic!("{renderer:?} {name}: {e}"));
                    for scale in [1.0, 3.0] {
                        let (painted, expected) = (paint_drawing(&d, scale), raster(renderer, code, theme, scale));
                        let diff = difference(&painted, &expected);
                        if diff >= 0.002 {
                            // Both pictures, to look at.
                            let dir = std::env::temp_dir();
                            let _ = painted.save_png(dir.join(format!("vn-{renderer:?}-{name}-{theme}-{scale}-shapes.png")));
                            let _ = expected.save_png(dir.join(format!("vn-{renderer:?}-{name}-{theme}-{scale}-resvg.png")));
                        }
                        // What differs is a few antialiased edge pixels: group
                        // opacity on shapes drawn on their own, rounding.
                        assert!(
                            diff < 0.002,
                            "{renderer:?} {name} ({theme}) at {scale}: {:.3} % of pixels differ",
                            diff * 100.0
                        );
                    }
                }
            }
        }
    }

    /// Treemap labels too long for their boxes are cut off at the box, as
    /// resvg draws them, not drawn across their neighbours.
    #[test]
    fn treemap_labels_are_clipped_as_resvg_clips_them() {
        // Past 20 leaves, merman keeps labels that overflow their boxes
        // (down to 4 px text) and leaves the cutting off to the clip.
        let many = |section: &str, names: &[&str]| {
            let mut code = format!("treemap-beta\n\"{section}\"\n");
            for (i, name) in names.iter().cycle().take(24).enumerate() {
                code += &format!("    \"{name} {i}\": {}\n", 1 + i % 5);
            }
            code
        };
        let codes = [
            many("Leaves", &["Extraordinarily long leaf name", "Short"]),
            many("A section title much too long for its box", &["Alpha leaf with a long name", "Beta", "Gamma leaf"]),
        ];
        for code in &codes {
            for theme in ["auto", "dark"] {
                let d = drawing_by(Renderer::Merman, code, theme, 0.0).expect("render");
                assert!(!d.clips.is_empty(), "{code}: no clips");
                for scale in [1.0, 3.0] {
                    let (painted, expected) = (paint_drawing(&d, scale), raster(Renderer::Merman, code, theme, scale));
                    // (Unclipped, 7 to 286 pixels differed.)
                    let differ = difference(&painted, &expected) * f64::from(painted.width() * painted.height());
                    assert!(differ < 5.0, "{code} ({theme}) at {scale}: {differ} pixels differ");
                }
            }
        }
    }

    /// Text is outlines (in the fonts the layout measured with), not text
    /// for the GUI to lay out again.
    #[test]
    fn text_is_outlines() {
        for renderer in RENDERERS {
            let plain = drawing_by(renderer, "flowchart LR\n  A[ ] --> B[ ]\n", "auto", 0.0).expect("render");
            let labelled = drawing_by(renderer, "flowchart LR\n  A[Hut] --> B[East trail]\n", "auto", 0.0).expect("render");
            let curves = |d: &ffi::DiagramDrawing| d.verbs.iter().filter(|&&v| v >= 2).count();
            assert!(curves(&labelled) > curves(&plain) + 20, "{renderer:?}");
        }
    }

    /// A `style` value that closes its attribute and adds an <image> of a
    /// local file: the file is not drawn (nor read).
    #[test]
    fn injected_images_of_files_are_not_drawn() {
        let dir = std::env::temp_dir().join(format!("vn-mermaid-image-{}", std::process::id()));
        std::fs::create_dir_all(&dir).expect("temp dir");
        let target = dir.join("red.svg");
        std::fs::write(
            &target,
            "<svg xmlns='http://www.w3.org/2000/svg' width='120' height='120'><rect width='120' height='120' fill='#ff0000'/></svg>",
        )
        .expect("write");
        let png = dir.join("red.png");
        // A 1 x 1 red PNG.
        std::fs::write(
            &png,
            [
                0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0x0d, 0x49, 0x48, 0x44, 0x52, 0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0,
                0, 0, 0x90, 0x77, 0x53, 0xde, 0, 0, 0, 0x0c, 0x49, 0x44, 0x41, 0x54, 0x08, 0xd7, 0x63, 0xf8, 0xcf, 0xc0, 0, 0, 0x03,
                0x01, 0x01, 0, 0x18, 0xdd, 0x8d, 0xb0, 0, 0, 0, 0, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
            ],
        )
        .expect("write");
        let injected = |file: &std::path::Path| {
            format!(
                "flowchart LR\nA-->B\nstyle A fill:#fff\"/><image href=\"{}\" x=\"0\" y=\"0\" width=\"120\" height=\"120\"/><rect fill=\"#fff\n",
                file.display()
            )
        };
        let mut results = Vec::new();
        for renderer in RENDERERS {
            results.push((renderer, drawing_by(renderer, &injected(&target), "default", 0.0)));
            results.push((renderer, drawing_by(renderer, &injected(&png), "default", 0.0)));
        }
        let _ = std::fs::remove_dir_all(&dir);
        for (renderer, result) in results {
            // The diagram still renders (so the test sees what would be drawn).
            let d = result.unwrap_or_else(|e| panic!("{renderer:?}: {e}"));
            assert!(d.pictures.is_empty(), "{renderer:?}: the injected file was read");
            assert!(!d.shapes.iter().any(|s| s.color & 0xffffff == 0xff0000), "{renderer:?}: the injected file was drawn");
        }
    }

    /// A raster data: picture inside the SVG still draws (Mermaid's C4
    /// person icon); a file named the same way does not, nor an SVG one
    /// (usvg would read it as a whole document each time it is drawn).
    #[test]
    fn data_images_still_draw() {
        let flatten = |href: &str| {
            let svg = format!(
                "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'><image width='40' height='40' href='{href}'/></svg>"
            );
            let tree = read_svg(&svg, String::from("sans-serif")).expect("parse");
            let mut flat = Flattener::new(40.0, 40.0, Stop::default());
            flat.group(tree.root(), Transform::identity(), 1.0).expect("flatten");
            flat.drawing
        };
        // A 40 x 40 red square, as SVG in base64, however its type is named.
        let red = base64(
            b"<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'><rect width='40' height='40' fill='#ff0000'/></svg>",
        );
        for mime in ["image/svg+xml", "text/plain", "image/png"] {
            let d = flatten(&format!("data:{mime};base64,{red}"));
            assert!(d.shapes.is_empty() && d.pictures.is_empty(), "{mime}: an SVG picture was read");
        }
        // A PNG is one, whatever its type is named.
        let png = base64(&png_header(40, 40));
        for mime in ["image/png", "text/plain", "image/svg+xml"] {
            let d = flatten(&format!("data:{mime};base64,{png}"));
            assert_eq!((d.pictures.len(), d.shapes.len()), (1, 1), "{mime}");
        }
        // The C4 person: a PNG, handed over as such, over its 48 x 48 box.
        let code = "C4Context\n  Person(a, \"Customer\", \"A customer\")\n  System(b, \"Bank\", \"The bank\")\n  Rel(a, b, \"Uses\")\n";
        let d = drawing(code, "auto").expect("render");
        assert_eq!(d.pictures.len(), 1);
        assert!(d.pictures[0].data.starts_with(b"\x89PNG"));
        assert_eq!((d.pictures[0].width, d.pictures[0].height), (48.0, 48.0));
        let shape = d.shapes.iter().find(|s| s.kind == 2).expect("picture shape");
        assert_eq!(shape.picture, 0);
        let ts = transform(shape.transform);
        assert!(ts.tx > 0.0 && ts.ty > 0.0 && ts.tx + 48.0 <= d.width && ts.ty + 48.0 <= d.height);
    }

    /// The start of a PNG that says it is `width` x `height` (all a size
    /// check reads; it is never decoded here).
    fn png_header(width: u32, height: u32) -> Vec<u8> {
        let mut png = vec![0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0x0d, b'I', b'H', b'D', b'R'];
        png.extend_from_slice(&width.to_be_bytes());
        png.extend_from_slice(&height.to_be_bytes());
        png.extend_from_slice(&[8, 6, 0, 0, 0, 0, 0, 0, 0]);
        png.extend_from_slice(&[0, 0, 0, 0, b'I', b'E', b'N', b'D', 0xae, 0x42, 0x60, 0x82]);
        png
    }

    fn base64(data: &[u8]) -> String {
        const DIGITS: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut out = String::new();
        for chunk in data.chunks(3) {
            let n = (u32::from(chunk[0]) << 16)
                | (u32::from(*chunk.get(1).unwrap_or(&0)) << 8)
                | u32::from(*chunk.get(2).unwrap_or(&0));
            for i in 0..4 {
                out.push(if i <= chunk.len() { DIGITS[(n >> (18 - 6 * i)) as usize & 63] as char } else { '=' });
            }
        }
        out
    }

    /// Markup adding `pictures` (width, height) as data: PNGs, each `copies`
    /// times.
    pub(crate) fn pictures_markup(pictures: &[(u32, u32)], copies: usize) -> String {
        let mut markup = String::new();
        for &(w, h) in pictures {
            let data = base64(&png_header(w, h));
            for c in 0..copies {
                markup.push_str(&format!("<image x=\"{}\" width=\"10\" height=\"10\" href=\"data:image/png;base64,{data}\"/>", c % 50));
            }
        }
        markup
    }

    /// Pictures a diagram's text adds are shared, not copied for each time
    /// they are drawn, and a diagram that would decode too many pixels, or
    /// draw pictures too many times, fails as too large.
    #[test]
    fn pictures_are_shared_and_limited() {
        let d = drawing(&with_markup(&pictures_markup(&[(4096, 4096)], 500)), "default").expect("render");
        assert_eq!(d.pictures.len(), 1, "one picture for all its uses");
        let drawn: Vec<_> = d.shapes.iter().filter(|s| s.kind == 2).collect();
        assert_eq!(drawn.len(), 500);
        assert!(drawn.iter().all(|s| s.picture == 0));
        // Each drawn 10 x 10 (the picture's box is its own size, in pixels).
        assert_eq!((d.pictures[0].width, d.pictures[0].height), (4096.0, 4096.0));
        assert!(drawn.iter().all(|s| (transform(s.transform).sx * 4096.0 - 10.0).abs() < 1e-3));
        // 5 x 16 million pixels: too many.
        let big: Vec<(u32, u32)> = (0..5).map(|i| (4096, 4096 - i)).collect();
        assert_eq!(drawing(&with_markup(&pictures_markup(&big, 1)), "default").err().as_deref(), Some("diagram too large"));
        // Drawn too often (more than a diagram's text can add: as an SVG).
        let svg = format!(
            "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'>{}</svg>",
            pictures_markup(&[(8, 8)], MAX_PICTURE_DRAWS + 1)
        );
        let tree = read_svg(&svg, String::from("sans-serif")).expect("parse");
        let mut flat = Flattener::new(40.0, 40.0, Stop::default());
        assert_eq!(flat.group(tree.root(), Transform::identity(), 1.0).err().as_deref(), Some("diagram too large"));
    }

    /// Markup Mermaid never writes is refused, before usvg reads it.
    #[test]
    fn foreign_markup_is_refused() {
        for markup in [
            "<use href=\"#x\"/>",
            "<pattern id=\"p\"/>",
            "<foreignObject/>",
            "<style>path{marker-mid:url(#m)}</style>",
            "<path d=\"M0 0 L1 1\" style=\"marker-start:url(#m)\"/>",
            "<path d=\"M0 0 L1 1\" marker-mid=\"url(#m)\"/>",
            "<marker id=\"m\"><path d=\"M0 0 L1 1\" marker-end=\"url(#n)\"/></marker>",
            "<g marker-end=\"url(#n)\"><marker id=\"m\"><path d=\"M0 0 L1 1\"/></marker></g>",
        ] {
            assert_eq!(drawing(&with_markup(markup), "default").err().as_deref(), Some(MARKUP_ERROR), "{markup}");
        }
        // (Mermaid drops a backslash; were one to reach the SVG, CSS could
        // name a marker in escapes.)
        let escaped = "<svg xmlns='http://www.w3.org/2000/svg'><style>path{m\\61rker-mid:url(#m)}</style></svg>";
        assert_eq!(read_svg(escaped, String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR));
        // Too deep.
        let deep = format!("{}{}", "<g>".repeat(MAX_SVG_DEPTH), "</g>".repeat(MAX_SVG_DEPTH));
        assert_eq!(drawing(&with_markup(&deep), "default").err().as_deref(), Some("diagram too large"));
        // Markers drawn too often: their content is counted each time.
        let mut many = String::from("<defs><marker id=\"m\">");
        many.push_str(&"<rect width=\"1\" height=\"1\"/>".repeat(1000));
        many.push_str("</marker></defs>");
        many.push_str(&"<path d=\"M0 0 L1 1\" marker-end=\"url(#m)\"/>".repeat(250));
        assert_eq!(drawing(&with_markup(&many), "default").err().as_deref(), Some("diagram too large"));
    }

    /// An SVG of `content`, 100 units square.
    fn svg_of(content: &str) -> String {
        format!("<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>{content}</svg>")
    }

    /// merman's labels: a group in `defs` (text and the box behind it, in a
    /// viewport) drawn once by `use`.
    const LABEL: &str = "<defs><g id='l'><svg width='40' height='20'><rect width='40' height='20' fill='#eee'/><text y='15'>hi</text></svg></g></defs>";

    /// What merman writes passes: labels drawn by reference, each once;
    /// drop shadows; CSS about markers that sets none.
    #[test]
    fn merman_markup_is_admitted() {
        for content in [
            format!("{LABEL}<use x='5' y='5' href='#l' style='opacity:1;filter:none'/>"),
            format!("{LABEL}<g><g><use href='#l'/></g></g>"),
            // Not drawn at all.
            LABEL.to_owned(),
            String::from(
                "<defs><filter id='s' width='130%' height='130%'><feDropShadow dx='4' dy='4' stdDeviation='0' flood-opacity='0.06' flood-color='#000'/></filter></defs><rect width='9' height='9' filter='url(#s)'/>",
            ),
            String::from("<style>#merman .marker{fill:#333;stroke:#333;}#merman .marker.cross{stroke:#333;}</style><path d='M0 0 L9 9'/>"),
            String::from("<style>#merman .node rect{filter:drop-shadow(1px 2px 2px rgba(185, 185, 185, 1));}</style><rect width='9' height='9' class='node'/>"),
        ] {
            let result = read_svg(&svg_of(&content), String::from("sans-serif"));
            assert!(result.is_ok(), "{content}: {:?}", result.err());
        }
    }

    /// Any other `use`, filter or marker CSS is refused, before usvg reads
    /// it: references to other files or to `data:` documents, to what is not
    /// a label, a label drawn twice or inside a marker, and filters that
    /// could do more than a shadow.
    #[test]
    fn other_references_and_filters_are_refused() {
        let refused = Some(MARKUP_ERROR);
        for content in [
            // Not this document's, or not a label.
            format!("{LABEL}<use href='other.svg#l'/>"),
            format!("{LABEL}<use href='file:///etc/passwd#l'/>"),
            format!("{LABEL}<use href='https://example.com/a.svg#l'/>"),
            format!("{LABEL}<use href='data:image/svg+xml;base64,PHN2Zy8+#l'/>"),
            format!("{LABEL}<use/>"),
            format!("{LABEL}<use href='#nothing'/>"),
            String::from("<rect id='r' width='9' height='9'/><use href='#r'/>"),
            String::from("<g id='g'><rect width='9' height='9'/></g><use href='#g'/>"),
            String::from("<defs><g id='l'><circle r='9'/></g></defs><use href='#l'/>"),
            String::from("<defs><g id='l'><image width='9' height='9' href='a.png'/></g></defs><use href='#l'/>"),
            String::from("<defs><g id='l'><text>x</text></g><g id='m'><use href='#l'/></g></defs><use href='#m'/>"),
            String::from("<defs><g id='l'><rect width='9' height='9' marker-end='url(#m)'/></g></defs><use href='#l'/>"),
            // Named twice, or drawn twice.
            format!("{LABEL}<g id='l'/><use href='#l'/>"),
            format!("{LABEL}<use href='#l'/><use href='#l'/>"),
            format!("{LABEL}<use href='#l' xlink:href='#l' xmlns:xlink='http://www.w3.org/1999/xlink'/>"),
            // Copied by a marker.
            format!("{LABEL}<defs><marker id='m'><use href='#l'/></marker></defs><path d='M0 0 L9 9' marker-end='url(#m)'/>"),
            // Filters: only a shadow, only in `defs`.
            String::from("<filter id='s'><feDropShadow/></filter>"),
            String::from("<defs><filter id='s'><feGaussianBlur stdDeviation='9'/></filter></defs>"),
            String::from("<defs><filter id='s'><feImage href='a.png'/></filter></defs>"),
            String::from("<defs><filter id='s'><rect width='9' height='9'/></filter></defs>"),
            String::from("<defs><filter id='s'><feDropShadow><rect width='9' height='9'/></feDropShadow></filter></defs>"),
            String::from("<defs><filter id='t'/><filter id='s' href='#t'/></defs>"),
            String::from("<defs><feDropShadow/></defs>"),
            // One shadow, as merman writes: usvg copies a filter's
            // primitives for every element that uses it.
            String::from("<defs><filter id='s'><feDropShadow/><feDropShadow/></filter></defs>"),
            format!("<defs><filter id='s'>{}</filter></defs>", "<feDropShadow dx='1'/>".repeat(1000)),
            // CSS that sets a marker, however written.
            String::from("<style>path{marker-end:url(#m)}</style>"),
            String::from("<style>path{MARKER-START : url(#m)}</style>"),
            String::from("<style>path{marker:url(#m)}</style>"),
            String::from("<style>path{marker-mid/* a comment */:url(#m)}</style>"),
            String::from("<style>path{mar/**/ker-end:url(#m)}</style>"),
            String::from("<path d='M0 0 L9 9' style='fill:none;marker-end:url(#m)'/>"),
            // As simplecss reads it: a `*` before a name is skipped.
            String::from("<style>path{*marker-end:url(#m)}</style>"),
            String::from("<path d='M0 0 L9 9' style='*marker:url(#m)'/>"),
        ] {
            assert_eq!(read_svg(&svg_of(&content), String::from("sans-serif")).err().as_deref(), refused, "{content}");
        }
    }

    /// Filters are left out before usvg reads the SVG (the shapes never draw
    /// them): usvg builds every filter an element names, for each element,
    /// however many there are, as attributes, in `style` or in a style sheet,
    /// important or not.
    #[test]
    fn filters_are_left_out_before_usvg_reads_them() {
        fn filtered(group: &usvg::Group) -> usize {
            group.filters().len()
                + group.children().iter().map(|node| if let usvg::Node::Group(g) = node { filtered(g) } else { 0 }).sum::<usize>()
        }
        const SHADOW: &str = "<defs><filter id='s'><feDropShadow dx='4' dy='4' stdDeviation='9'/></filter></defs>";
        let many = format!("{} blur(9) drop-shadow(1px 1px 9px black)", vec!["url(#s)"; 100].join(" "));
        let rects = |attributes: &str| format!("<rect width='9' height='9' {attributes}/>").repeat(1000);
        for (name, content) in [
            ("one shadow", format!("{SHADOW}<rect width='9' height='9' filter='url(#s)'/>")),
            ("attributes", format!("{SHADOW}{}", rects(&format!("filter='{many}'")))),
            ("style", format!("{SHADOW}{}", rects(&format!("style='filter:{many} !important'")))),
            ("style sheet", format!("{SHADOW}<style>rect{{filter:{many} !important}}</style>{}", rects(""))),
            ("merman's", String::from("<style>#merman .node rect{filter:drop-shadow(1px 2px 2px rgba(185, 185, 185, 1));}</style><rect width='9' height='9' class='node'/>")),
        ] {
            let start = crate::cpu_time::Instant::now();
            let tree = read_svg(&svg_of(&content), String::from("sans-serif")).unwrap_or_else(|e| panic!("{name}: {e}"));
            let took = start.elapsed();
            eprintln!("{name}: {took:?}");
            assert_eq!(filtered(tree.root()), 0, "{name}");
            // The shapes are still there.
            assert!(tree.root().has_children(), "{name}");
            assert!(took.as_secs_f64() < 1.0, "{name} took {took:?}");
        }
    }

    /// A formula's emoji is a PNG picture carried in the SVG (RaTeX draws it
    /// so): admitted in a label, counted with the label where it is drawn,
    /// and still a picture of the SVG's own (never a file, never an SVG).
    #[test]
    fn label_pictures_are_inline_png_only() {
        let png = base64(&png_header(8, 8));
        let label = |href: &str| {
            format!("<defs><g id='m'><svg width='16' height='16' viewBox='0 0 1 1'><image width='1' height='1' href='{href}'/></svg></g></defs><use href='#m'/>")
        };
        let result = read_svg(&svg_of(&label(&format!("data:image/png;base64,{png}"))), String::from("sans-serif"));
        assert!(result.is_ok(), "{:?}", result.err());
        for href in [
            String::from("emoji.png"),
            String::from("file:///etc/passwd"),
            format!("data:image/svg+xml;base64,{png}"),
            format!("data:text/plain;base64,{png}"),
        ] {
            assert_eq!(read_svg(&svg_of(&label(&href)), String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{href}");
        }
        // Its data counts where the label is drawn too.
        let big = format!("data:image/png;base64,{}", "A".repeat(MAX_PICTURE_DATA * 3 / 5));
        assert!(read_svg(&svg_of(&label(&big).replace("<use href='#m'/>", "")), String::from("sans-serif")).is_ok());
        assert_eq!(read_svg(&svg_of(&label(&big)), String::from("sans-serif")).err().as_deref(), Some("diagram too large"));
    }

    /// usvg lays a text out in time that grows with the square of its length
    /// (88 000 characters on one line took 12 s, 10 000 0.2 s): a text
    /// longer than `MAX_TEXT_CHARS` is too large, before usvg reads it.
    /// Wrapped labels are many short lines; only an unbreakable run is long.
    #[test]
    fn long_texts_are_refused_before_usvg_lays_them_out() {
        let text = |chars: usize| svg_of(&format!("<text><tspan>{}</tspan>{}</text>", "a".repeat(chars / 2), "b".repeat(chars - chars / 2)));
        assert!(read_svg(&text(MAX_TEXT_CHARS), String::from("sans-serif")).is_ok());
        assert_eq!(read_svg(&text(MAX_TEXT_CHARS + 1), String::from("sans-serif")).err().as_deref(), Some("diagram too large"));
        for renderer in RENDERERS {
            let code = format!("flowchart TD\n  A[\"{}\"]\n", "a+b+".repeat(3000));
            let start = crate::cpu_time::Instant::now();
            assert_eq!(drawing_by(renderer, &code, "auto", 0.0).err().as_deref(), Some("diagram too large"), "{renderer:?}");
            let huge = format!("flowchart TD\n  A[\"{}\"]\n", "a+b+".repeat(22000));
            assert_eq!(drawing_by(renderer, &huge, "auto", 0.0).err().as_deref(), Some("diagram too large"), "{renderer:?}");
            assert!(start.elapsed().as_secs_f64() < 3.0, "{renderer:?}: {:?}", start.elapsed());
        }
        // Many lines of a long label are fine.
        assert!(drawing_by(Renderer::Merman, &chain(60, 20), "auto", 0.0).is_ok());
    }

    /// merman's formulas (Mermaid's `$$…$$`) are labels too: a group in
    /// `defs` drawn once by `use`, its glyphs as paths in a viewport, with the
    /// text around them. Their paths are counted where they are drawn, as
    /// any label's content; under a marker, drawn twice, or too large, they
    /// are refused as other labels are.
    #[test]
    fn formulas_are_admitted_as_labels() {
        let formula = |path: &str| {
            format!(
                "<defs><g id='m'><g data-merman-prepared-math-width='12'><g transform='translate(0 0)'><svg x='0' y='0' width='12' height='28' viewBox='0 0 0.7 1.8'><path d='{path}' fill='rgba(51,51,51,1)' fill-rule='nonzero' stroke='none' style='fill:rgba(51,51,51,1)!important'/><rect x='0' y='0.9' width='0.7' height='0.04' fill='rgba(51,51,51,1)'/></svg></g><text x='14' y='10' xml:space='preserve' style='font-size:16px'><tspan>of a circle</tspan></text></g></g></defs>"
            )
        };
        let small = formula("M0.569 0.036 Q0.569 0.049 0.531 0.197 L0.5 0.4 Z");
        let content = format!("{small}<g class='label'><use class='merman-prepared-math-native' transform='translate(52 0)' href='#m'/></g>");
        let result = read_svg(&svg_of(&content), String::from("sans-serif"));
        assert!(result.is_ok(), "{:?}", result.err());
        for content in [
            format!("{small}<use href='#m'/><use href='#m'/>"),
            format!("{small}<g marker-end='url(#k)'><use href='#m'/></g><defs><marker id='k'><rect width='1' height='1'/></marker></defs>"),
            formula("M0 0 L1 1' marker-end='url(#k)") + "<use href='#m'/><defs><marker id='k'><rect width='1' height='1'/></marker></defs>",
        ] {
            assert_eq!(read_svg(&svg_of(&content), String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{content}");
        }
        // A formula's outline counts again where it is drawn: one that fits
        // once does not fit twice.
        let long = formula(&format!("M0 0{}", " L0.1 0.1".repeat(MAX_SHAPE_POINTS * 3 / 5)));
        assert!(read_svg(&svg_of(&long), String::from("sans-serif")).is_ok());
        let drawn = format!("{long}<use href='#m'/>");
        assert_eq!(read_svg(&svg_of(&drawn), String::from("sans-serif")).err().as_deref(), Some("diagram too large"));
    }

    /// merman's accessible description (`desc`, at the top) and treemap
    /// labels' clipping (a `clipPath` of one rectangle, by id) are admitted;
    /// any other description or clipping is refused.
    #[test]
    fn descriptions_and_label_clips_are_admitted_as_merman_writes_them() {
        let clip = "<g><clipPath id='c'><rect width='90' height='25'/></clipPath><text x='5' y='12' clip-path='url(#c)'>label</text></g>";
        for content in [
            String::from("<desc>A tree of visits</desc><rect width='9' height='9'/>"),
            String::from(clip),
            String::from("<g><clipPath id='c'/><text clip-path='url(#c)'>label</text></g>"),
        ] {
            let result = read_svg(&svg_of(&content), String::from("sans-serif"));
            assert!(result.is_ok(), "{content}: {:?}", result.err());
        }
        for content in [
            String::from("<g><desc>nested</desc></g>"),
            String::from("<desc><rect width='9' height='9'/></desc>"),
            String::from("<clipPath id='c'><path d='M0 0 L9 9'/></clipPath>"),
            String::from("<clipPath id='c'><text>x</text></clipPath>"),
            String::from("<clipPath id='c'><rect width='9' height='9'/><rect width='9' height='9'/></clipPath>"),
            String::from("<clipPath id='c'><rect width='9' height='9' transform='scale(9)'/></clipPath>"),
            String::from("<clipPath id='c'><rect width='9' height='9' clip-path='url(#d)'/></clipPath>"),
            String::from("<clipPath id='c' clipPathUnits='objectBoundingBox'><rect width='1' height='1'/></clipPath>"),
            String::from("<clipPath id='c' clip-path='url(#d)'><rect width='9' height='9'/></clipPath>"),
            format!("{LABEL}<clipPath id='c'><use href='#l'/></clipPath>"),
            String::from("<defs><marker id='m'><clipPath id='c'><rect width='9' height='9'/></clipPath></marker></defs>"),
        ] {
            assert_eq!(read_svg(&svg_of(&content), String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{content}");
        }
        // Through merman: a treemap, and a diagram with a description.
        for code in [
            "treemap-beta\n\"Section\"\n    \"Leaf A\": 10\n    \"Leaf B\": 20\n",
            "flowchart TD\n  accTitle: Visits\n  accDescr: A tree of visits\n  A --> B\n",
        ] {
            let result = drawing_by(Renderer::Merman, code, "auto", 0.0);
            assert!(result.is_ok(), "{code}: {:?}", result.err());
        }
    }

    /// CSS cannot change what a clip is: no clip paths or clip rules set by
    /// it (merman's only one is `clip-path: none`), and a clip moved, put on
    /// a clip, or with anything but one plain rectangle in it, however that
    /// came about, is refused when it is turned into shapes, not drawn some
    /// other way.
    #[test]
    fn css_cannot_change_label_clips() {
        let drawn = |content: &str| read_svg(&svg_of(content), String::from("sans-serif")).and_then(|t| tree_drawing(&t, &Stop::default()));
        let clip = "<clipPath id='c'><rect width='90' height='25'/></clipPath><clipPath id='d'><rect width='9' height='9'/></clipPath>";
        let label = "<text x='5' y='12' clip-path='url(#c)'>label</text>";
        for content in [
            format!("{clip}{label}<text style='clip-path: none'>x</text><g style='CLIP-PATH:none !important'/>"),
            format!("{clip}<style>.treemapLabel{{fill:red}}</style>{label}"),
        ] {
            let result = drawn(&content);
            assert!(result.is_ok(), "{content}: {:?}", result.err());
        }
        // Refused as markup.
        for content in [
            format!("<style>#c{{clip-path:url(#d)}}</style>{clip}{label}"),
            format!("<style>#c rect {{ CLIP-PATH : url(#d) }}</style>{clip}{label}"),
            format!("<style>rect{{clip-path:/* none */url(#d)}}</style>{clip}{label}"),
            format!("<style>rect{{clip-rule:evenodd}}</style>{clip}{label}"),
            format!("{clip}<g style='clip-path:url(#c)'>{label}</g>"),
            format!("{clip}<g style='fill:red;clip-path: url(#d)'>{label}</g>"),
            format!("{clip}<text style='clip-rule: nonzero'>x</text>"),
            // As simplecss reads it (usvg's CSS reader): a `*` before a
            // name is skipped, a comment before the colon too.
            format!("<style>rect{{*clip-rule:evenodd}}</style>{clip}{label}"),
            format!("<style>#c{{ *clip-path : url(#d) }}</style>{clip}{label}"),
            format!("{clip}<g style='*clip-path:url(#c)'>{label}</g>"),
            format!("{clip}<text style='fill:red; *clip-rule:evenodd'>x</text>"),
            format!("{clip}<g style='clip-path/* x */:url(#c)'>{label}</g>"),
        ] {
            assert_eq!(read_svg(&svg_of(&content), String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{content}");
        }
        // Admitted as markup, refused as shapes. (Paint does not count: usvg
        // fills a clip's content black, and never strokes it.)
        for content in [
            format!("<style>#c{{transform:scale(2)}}</style>{clip}{label}"),
            format!("<style>rect{{transform:scale(2)}}</style>{clip}{label}"),
            format!("<style>rect{{visibility:hidden}}</style>{clip}{label}"),
        ] {
            assert!(read_svg(&svg_of(&content), String::from("sans-serif")).is_ok(), "{content}");
            assert_eq!(drawn(&content).err().as_deref(), Some(MARKUP_ERROR), "{content}");
        }
    }

    /// usvg draws markers on a label's box too, with marker properties it
    /// inherits from the `use` and the groups around it; those copies are
    /// not counted, so a `use` under a marker property is refused (as is a
    /// label in `defs` under one).
    #[test]
    fn labels_cannot_inherit_markers() {
        let marker = "<defs><marker id='m' markerWidth='4' markerHeight='4'><rect width='1' height='1'/></marker></defs>";
        for content in [
            format!("{marker}{LABEL}<use href='#l' marker-start='url(#m)'/>"),
            format!("{marker}{LABEL}<use href='#l' marker-end='url(#m)'/>"),
            format!("{marker}{LABEL}<g marker-end='url(#m)'><g><use href='#l'/></g></g>"),
            format!("{marker}<defs marker-start='url(#m)'><g id='l'><svg><rect width='9' height='9'/></svg></g></defs><use href='#l'/>"),
            format!("{marker}{LABEL}<use href='#l' style='marker-end:url(#m)'/>"),
            format!("{marker}{LABEL}<g style='marker-start:url(#m)'><use href='#l'/></g>"),
        ] {
            assert_eq!(read_svg(&svg_of(&content), String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{content}");
        }
        // `none` draws nothing.
        let none = format!("{marker}{LABEL}<g marker-end='none'><use href='#l'/></g>");
        assert!(read_svg(&svg_of(&none), String::from("sans-serif")).is_ok());
    }

    /// What a label holds is counted again where it is drawn: many big
    /// labels are too large, as their copies would be.
    #[test]
    fn label_copies_are_counted() {
        let labels = |count: usize, rects: usize| {
            let mut content = String::from("<defs>");
            for i in 0..count {
                content.push_str(&format!("<g id='l{i}'><svg>{}</svg></g>", "<rect width='1' height='1'/>".repeat(rects)));
            }
            content.push_str("</defs>");
            for i in 0..count {
                content.push_str(&format!("<use href='#l{i}'/>"));
            }
            svg_of(&content)
        };
        assert!(read_svg(&labels(50, 100), String::from("sans-serif")).is_ok());
        // 120 000 elements written, 240 000 with the copies.
        let start = crate::cpu_time::Instant::now();
        assert_eq!(read_svg(&labels(120, 1000), String::from("sans-serif")).err().as_deref(), Some("diagram too large"));
        assert!(start.elapsed().as_secs_f64() < 2.0, "took {:?}", start.elapsed());
    }

    /// An SVG with a marker of `content` (repeated `copies` times) and
    /// `shapes`, around which `around` wraps (`{}` marks where they go).
    fn marker_svg(marker: &str, content: &str, copies: usize, around: &str, shapes: &str) -> String {
        let defs = format!("<defs>{}{}</marker></defs>", marker, content.repeat(copies));
        format!("<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>{defs}{}</svg>", around.replace("{}", shapes))
    }

    /// However a marker is named (quoted, spaced, through entities, set on
    /// a group around the shapes, on shapes other than paths), what it
    /// draws is counted; a name usvg might read otherwise than this check is
    /// refused. Each of these would have usvg build 250 000 copies of a
    /// rectangle or more (the auditor's 90 KB diagram took 5.7 s and 2 GiB).
    #[test]
    fn every_way_of_naming_a_marker_is_counted() {
        let rects = "<rect width='1' height='1'/>";
        let path = |reference: &str| format!("<path d='M0 0 L1 1' stroke='#000' marker-end=\"{reference}\"/>");
        let mut cases: Vec<(String, String)> = Vec::new();
        for reference in [
            "url(#m)",
            "url('#m')",
            "url(&quot;#m&quot;)",
            "url(&#35;m)",
            "url( #m )",
            "url(\t#m\t)",
            "url(#m)  ",
            "  url( ' #m ' )",
            "url(#m) none",
            "url('m')",
            "url(#n)",
            "#m",
        ] {
            let svg = marker_svg("<marker id='m'>", rects, 1000, "{}", &path(reference).repeat(250));
            cases.push((reference.to_owned(), svg));
        }
        let plain = || path("url(#m)").repeat(250);
        // On a group around the shapes.
        let grouped = "<path d='M0 0 L1 1' stroke='#000'/>".repeat(250);
        cases.push((String::from("group"), marker_svg("<marker id='m'>", rects, 1000, "<g marker-end=\"url('#m')\">{}</g>", &grouped)));
        // Rectangles, circles and ellipses draw markers too.
        for shape in ["<rect width='2' height='2'", "<circle r='2'", "<ellipse rx='2' ry='2'"] {
            let shapes = format!("{shape} stroke='#000' marker-end='url(#m)'/>").repeat(250);
            cases.push((shape.to_owned(), marker_svg("<marker id='m'>", rects, 1000, "{}", &shapes)));
        }
        // Names given otherwise than as `id`, or given twice: usvg takes the
        // last element of a name.
        cases.push((String::from("xml:id"), marker_svg("<marker xml:id='m'>", rects, 1000, "{}", &plain())));
        let small_then_big = format!("<marker id='m'>{rects}</marker><marker id='m'>");
        cases.push((String::from("duplicate"), marker_svg(&small_then_big, rects, 1000, "{}", &plain())));
        // A second marker of the name that usvg leaves out of its tree (in
        // text, which keeps only text), leaving the first one.
        let hidden = "<text><marker id='m'/></text>{}";
        cases.push((String::from("duplicate in text"), marker_svg("<marker id='m'>", rects, 1000, hidden, &plain())));
        // Text in a marker is laid out for each copy.
        let text = format!("<text>{}</text>", "x".repeat(4000));
        cases.push((String::from("text"), marker_svg("<marker id='m'>", &text, 1, "{}", &path("url(#m)").repeat(125))));
        let mut passed = Vec::new();
        for (name, svg) in &cases {
            let start = crate::cpu_time::Instant::now();
            let result = read_svg(svg, String::from("sans-serif"));
            let took = start.elapsed();
            eprintln!("{name}: {:?} in {took:?}", result.as_ref().err());
            if result.is_ok() || took.as_secs_f64() >= 1.0 {
                passed.push(format!("{name} ({took:?})"));
            }
        }
        assert!(passed.is_empty(), "read: {passed:?}");
        // Through a diagram's text, as the auditor's diagrams did.
        let mut markup = String::from("<defs><marker id=\"m\">");
        markup.push_str(&"<rect width=\"1\" height=\"1\"/>".repeat(1000));
        markup.push_str("</marker></defs>");
        markup.push_str(&"<path d=\"M0 0 L1 1\" marker-end=\"url(&quot;#m&quot;)\"/>".repeat(250));
        assert!(drawing(&with_markup(&markup), "default").is_err());
        // A few copies of a marker, however it is named, still draw.
        for reference in ["url(#m)", "url('#m')", "url( #m )", "none"] {
            let svg = marker_svg("<marker id='m' markerWidth='4' markerHeight='4'>", rects, 3, "{}", &path(reference).repeat(3));
            assert!(read_svg(&svg, String::from("sans-serif")).is_ok(), "{reference}");
        }
    }

    /// An attribute given twice on one element (once in a namespace usvg
    /// also reads, such as `xml:`) is refused: usvg takes the first copy and
    /// a check might take the other. With a marker named in the first copy
    /// and `none` in the second, 250 paths drew 1000 rectangles each
    /// (250 250 paths) past the count.
    #[test]
    fn attributes_given_twice_are_refused() {
        let rects = "<rect width='1' height='1'/>";
        let ns = "xmlns:s='http://www.w3.org/2000/svg'";
        for (first, second) in
            [("marker-end", "xml:marker-end"), ("xml:marker-end", "marker-end"), ("s:marker-start", "marker-start")]
        {
            let shapes = format!("<path {ns} d='M0 0 L1 1' stroke='#000' {first}='url(#m)' {second}='none'/>").repeat(250);
            let svg = marker_svg("<marker id='m'>", rects, 1000, "{}", &shapes);
            assert_eq!(read_svg(&svg, String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{first}, {second}");
        }
        // Any attribute: either copy might be the one drawn.
        for markup in ["<circle r='1' xml:r='1e38'/>", "<path d='M0 0' xml:d='M0 0 L1 1'/>", "<rect width='1' xml:height='1' height='1'/>"] {
            let svg = format!("<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>{markup}</svg>");
            assert_eq!(read_svg(&svg, String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{markup}");
        }
        // Through a diagram's text.
        let markup = "<path d=\"M0 0 L1 1\" marker-end=\"none\" xml:marker-end=\"none\"/>";
        assert_eq!(drawing(&with_markup(markup), "default").err().as_deref(), Some(MARKUP_ERROR));
    }

    /// Outline points in usvg's tree for `svg`, and as `check_markup`
    /// counted them beforehand.
    fn built_and_counted(svg: &str) -> (usize, usize) {
        fn points(group: &usvg::Group) -> usize {
            group
                .children()
                .iter()
                .map(|node| match node {
                    usvg::Node::Group(group) => points(group),
                    usvg::Node::Path(path) => path.data().points().len(),
                    _ => 0,
                })
                .sum()
        }
        let xml = usvg::roxmltree::Document::parse(svg).expect("xml");
        let counted = check_markup(&xml, &Stop::default()).expect("check");
        let tree = read_svg(svg, String::from("sans-serif")).expect("read");
        (points(tree.root()), counted)
    }

    /// What shapes' outlines will hold is counted before usvg builds them,
    /// and too much is refused. An arc is drawn with more curves the larger
    /// its radius: a 30-byte circle of radius 1e38 made 9.7 million points
    /// (80 MB, 0.3 s), and svgtypes hands a path's arc over a curve at a
    /// time from the front of a list, so an arc of radius 1e30 (224 000
    /// points) took 5 s and one of 1e38 did not end. Each copy of a marker
    /// carries all of its outline: a path of 20 000 segments in a marker,
    /// drawn 600 times, made 12 million points.
    #[test]
    fn outlines_are_counted_before_they_are_built() {
        let svg = |content: &str| format!("<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>{content}</svg>");
        let too_large = Some("diagram too large");
        for markup in [
            String::from("<circle r='1e38' fill='#000'/>"),
            String::from("<ellipse rx='1' ry='1e38' fill='#000'/>"),
            String::from("<ellipse rx='1e38' fill='#000'/>"),
            String::from("<rect width='3e38' height='3e38' rx='1e38' fill='#000'/>"),
            String::from("<rect width='3e38' height='3e38' ry='1e38' fill='#000'/>"),
            String::from("<path fill='#000' d='M-1e20 0A1e20 1e20 0 1 1 1e20 0'/>"),
            String::from("<path fill='#000' d='m-1e20 0a1e20 1e20 0 1 1 2e20 0'/>"),
            // Radii too small to reach the arc's end are scaled up to it.
            String::from("<path fill='#000' d='M0 0A1e-4 1 0 1 1 20000 0'/>"),
            String::from("<path fill='#000' d='M0 0h1e20 Z a1 1 0 1 1 1e20 0'/>"),
            // Data usvg reads in SVG's namespace too.
            String::from("<path xmlns:s='http://www.w3.org/2000/svg' fill='#000' s:d='M-1e20 0A1e20 1e20 0 1 1 1e20 0'/>"),
            // Many copies of a marker's long path.
            format!(
                "<defs><marker id='m'><path d='M0 0{}' stroke='#000'/></marker></defs><g marker-start='url(#m)' marker-end='url(#m)'>{}</g>",
                "h1".repeat(20_000),
                "<circle r='1'/>".repeat(300)
            ),
            // Or one long path.
            format!("<path stroke='#000' d='M0 0{}'/>", "h1".repeat(MAX_POINT_FLOATS / 2)),
        ] {
            let short: String = markup.chars().take(80).collect();
            assert_eq!(read_svg(&svg(&markup), String::from("sans-serif")).err().as_deref(), too_large, "{short}");
        }
        // Radii in units that depend on fonts or the viewport are not what
        // Mermaid writes.
        for markup in ["<circle r='1e30em'/>", "<g font-size='1e30'><circle r='1em'/></g>", "<ellipse rx='50%' ry='1'/>", "<rect width='9' height='9' rx='1in'/>"] {
            assert_eq!(read_svg(&svg(markup), String::from("sans-serif")).err().as_deref(), Some(MARKUP_ERROR), "{markup}");
        }
        // Through a diagram's text.
        assert_eq!(drawing(&with_markup("<circle r=\"1e38\" fill=\"#000\"/>"), "default").err().as_deref(), too_large);
    }

    /// The count is of all that usvg builds, and not much more.
    #[test]
    fn outlines_are_counted_in_full() {
        let svg = |content: &str| format!("<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>{content}</svg>");
        for markup in [
            String::from("<circle r='40' fill='#000'/><ellipse rx='3' ry='900' fill='#000'/>"),
            String::from("<rect width='90' height='40' rx='5' fill='#000'/><rect width='9' height='9' fill='#000'/>"),
            String::from("<path fill='#000' d='M0 0A10 10 0 1 1 20 0a5 1 30 0 0 3 4 l1 1 h2v2c1 1 2 2 3 3s1 1 2 2q1 1 2 2t3 3zm5 5 L9 9 A1e-3 1 0 1 1 2 0'/>"),
            String::from("<polyline points='0 0 1 1 2 0 3 1' stroke='#000'/><polygon points='0 0 1 1 2 0' fill='#000'/><line x2='5' y2='5' stroke='#000'/>"),
            format!(
                "<defs><marker id='m' markerWidth='4' markerHeight='4'><path d='M0 0 L3 1 L0 2 Z' fill='#000'/><circle r='1'/></marker></defs><path d='M0 0 L9 9' stroke='#000' marker-start='url(#m)' marker-end='url(#m)'/>{}",
                "<line x2='5' y2='5' stroke='#000' marker-end='url(#m)'/>".repeat(3)
            ),
        ] {
            let (built, counted) = built_and_counted(&svg(&markup));
            eprintln!("{built} points built, {counted} counted");
            assert!(built <= counted && counted <= 2 * built + 32, "{built} built, {counted} counted: {markup}");
        }
    }

    /// The largest legitimate diagrams stay well within the limits on
    /// elements, depth and shapes.
    #[test]
    fn legitimate_diagrams_are_within_the_markup_limits() {
        let mut codes: Vec<(String, String)> = KINDS.iter().map(|&(name, code)| (name.to_owned(), code.to_owned())).collect();
        codes.push((String::from("chain 120"), chain(120, 3)));
        codes.push((String::from("messages 500"), messages(500)));
        codes.push((String::from("class 100"), class_dense(100)));
        codes.push((String::from("gantt 2000"), format!("gantt\ndateFormat YYYY-MM-DD\n{}", "T :t, 2024-01-01, 1d\n".repeat(2000))));
        let mut nested = String::from("flowchart TD\n");
        for i in 0..12 {
            nested.push_str(&format!("subgraph S{i}\nN{i}[n]\n"));
        }
        nested.push_str(&"end\n".repeat(12));
        codes.push((String::from("nested subgraphs"), nested));
        codes.push((String::from("c4"), String::from("C4Context\n  Person(a, \"Customer\", \"A customer\")\n  System(b, \"Bank\", \"The bank\")\n  Rel(a, b, \"Uses\")\n")));
        for (name, code) in &codes {
            let parsed = parse_mermaid_strict(code).expect("parse");
            let theme = theme("auto");
            let layout = compute_layout(&parsed.graph, &theme, &LayoutConfig::default());
            let svg = render_svg(&layout, &theme, &LayoutConfig::default());
            let xml = usvg::roxmltree::Document::parse(&svg).expect("xml");
            let elements = xml.descendants().filter(|n| n.is_element()).count();
            let depth = xml.descendants().map(|n| n.ancestors().count()).max().unwrap_or(0);
            let d = drawing(code, "auto").unwrap_or_else(|e| panic!("{name}: {e}"));
            eprintln!("{name}: {elements} elements, depth {depth}, {} shapes", d.shapes.len());
            assert!(elements * 10 < MAX_SVG_ELEMENTS && depth * 4 < MAX_SVG_DEPTH && d.shapes.len() * 10 < MAX_SHAPES, "{name}");
        }
    }

    /// A diagram whose text adds `markup` to its SVG (through a sequence
    /// diagram's box colour, which reaches the SVG as written).
    pub(crate) fn with_markup(markup: &str) -> String {
        format!("sequenceDiagram\nbox '#fff\"/>{markup}<rect fill=\"#fff' G\nparticipant A\nend\nA->>A: x\n")
    }

    /// SVG pictures inside SVG pictures, `levels` deep, each drawn `copies`
    /// times by reference: usvg reads a nested picture again for every
    /// reference, so the work multiplies with each level.
    pub(crate) fn nested_svg_pictures(levels: usize, copies: usize) -> String {
        let picture = |svg: &str| {
            format!(
                "<image id='q' width='10' height='10' href='data:image/svg+xml;base64,{}'/>{}",
                base64(svg.as_bytes()),
                "<use href='#q'/>".repeat(copies)
            )
        };
        let svg = |content: &str| format!("<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>{content}</svg>");
        let mut inner = svg("<rect width='10' height='10' fill='#ff0000'/>");
        for _ in 1..levels {
            inner = svg(&picture(&inner));
        }
        with_markup(&picture(&inner).replace('\'', "\""))
    }

    /// Markers whose shapes carry markers, `levels` deep, each with
    /// `vertices` points: every vertex draws the next marker's content.
    pub(crate) fn nested_markers(levels: usize, vertices: usize) -> String {
        let line: String = (0..vertices).map(|i| format!("L{} {} ", i % 7, i % 5)).collect();
        let mut markup = String::from("<defs>");
        markup.push_str("<marker id=\"m0\" markerWidth=\"4\" markerHeight=\"4\"><rect width=\"1\" height=\"1\"/></marker>");
        for level in 1..=levels {
            markup.push_str(&format!(
                "<marker id=\"m{level}\" markerWidth=\"4\" markerHeight=\"4\"><path d=\"M0 0 {line}\" stroke=\"#000\" marker-mid=\"url(#m{})\"/></marker>",
                level - 1
            ));
        }
        markup.push_str(&format!("</defs><path d=\"M0 0 {line}\" stroke=\"#000\" marker-mid=\"url(#m{levels})\"/>"));
        with_markup(&markup)
    }

    /// Markup a diagram's text adds to its SVG that would make usvg build a
    /// huge tree (pictures inside pictures, markers inside markers, shared
    /// copies) is refused before usvg reads it: quickly, and without the
    /// gigabytes it would take (4 levels of 60 copies of a picture ran out
    /// of memory and aborted the app).
    #[test]
    fn injected_amplifying_markup_fails_fast() {
        for (name, code) in [
            ("pictures 3 x 100", nested_svg_pictures(3, 100)),
            ("pictures 4 x 60", nested_svg_pictures(4, 60)),
            ("markers 3 x 30", nested_markers(3, 30)),
        ] {
            assert!(code.len() < 16 * 1024, "{name}: {} bytes", code.len());
            let start = crate::cpu_time::Instant::now();
            let result = drawing(&code, "default");
            let took = start.elapsed();
            eprintln!("{name}: {:?} in {took:?}", result.as_ref().err());
            assert!(result.is_err(), "{name} rendered");
            assert!(took.as_secs_f64() < 1.0, "{name} took {took:?}");
        }
    }

    #[test]
    fn reports_syntax_errors() {
        for renderer in RENDERERS {
            assert!(drawing_by(renderer, "not a diagram %%%", "default", 0.0).is_err(), "{renderer:?}");
        }
    }

    /// A chain of `n` boxes, each with a `words`-word label.
    pub(crate) fn chain(n: usize, words: usize) -> String {
        let label = "label ".repeat(words);
        let mut code = String::from("flowchart LR\n");
        for i in 0..n {
            code.push_str(&format!("N{i}[\"{label}\"] --> N{}\n", i + 1));
        }
        code
    }

    #[test]
    fn oversized_source_is_rejected_quickly() {
        for renderer in RENDERERS {
            let start = crate::cpu_time::Instant::now();
            let label = format!("flowchart LR\nA[\"{}\"] --> B\n", "x".repeat(200_000));
            assert_eq!(drawing_by(renderer, &label, "auto", 0.0).err().as_deref(), Some("diagram too large"));
            let blob = format!("flowchart LR\n{}", "A-->B\n".repeat(50_000));
            assert_eq!(drawing_by(renderer, &blob, "auto", 0.0).err().as_deref(), Some("diagram too large"));
            assert!(start.elapsed().as_secs() < 2, "{renderer:?} took {:?}", start.elapsed());
        }
    }

    #[test]
    fn large_legitimate_diagram_still_renders() {
        // About 20 KB of source: bigger than anyone draws by hand.
        let code = chain(120, 3);
        assert!(code.len() < MAX_SOURCE_BYTES);
        for renderer in RENDERERS {
            let d = drawing_by(renderer, &code, "auto", 0.0).unwrap_or_else(|e| panic!("{renderer:?}: {e}"));
            assert!(d.points.len() <= MAX_POINT_FLOATS);
            assert!(d.width > 120.0 * 50.0, "{renderer:?}: {}", d.width);
        }
    }

    #[test]
    fn long_labels_still_render() {
        // Within the limits however wide: shapes have no pixels to run out of.
        let code = chain(60, 20);
        for renderer in RENDERERS {
            let d = drawing_by(renderer, &code, "auto", 0.0).unwrap_or_else(|e| panic!("{renderer:?}: {e}"));
            eprintln!("{renderer:?}: 60 boxes of 20 words: {} x {}, {} floats", d.width, d.height, d.points.len());
            assert!(d.points.len() <= MAX_POINT_FLOATS);
        }
    }

    #[test]
    fn huge_diagrams_fail_without_allocating_gigabytes() {
        for renderer in RENDERERS {
            let start = crate::cpu_time::Instant::now();
            // Within the source limit, but too much to lay out or to draw.
            let code = chain(700, 20);
            assert!(code.len() <= MAX_SOURCE_BYTES, "{}", code.len());
            assert_eq!(drawing_by(renderer, &code, "auto", 0.0).err().as_deref(), Some("diagram too large"), "{renderer:?}");
            assert!(start.elapsed().as_secs() < 20, "{renderer:?} took {:?}", start.elapsed());
        }
    }

    #[test]
    fn too_many_outlines_are_refused() {
        // Affordable to lay out, but more outline points than the GUI keeps.
        let code = chain(250, 40);
        assert!(code.len() <= MAX_SOURCE_BYTES, "{}", code.len());
        assert!(affordable(&code));
        assert_eq!(drawing(&code, "auto").err().as_deref(), Some("diagram too large"));
    }

    // --- Layout cost limits ---

    #[test]
    fn the_steps_are_those_of_render_with_options() {
        // (Text is measured in the bundled fonts from the first call on; were
        // it made by another test between the two layouts, they would differ.)
        fonts();
        let code = "flowchart LR\n A[Start] --> B{Is it?}\n B -->|Yes| C[OK]\n B -->|No| D[End]\n";
        let options = mermaid_rs_renderer::RenderOptions { theme: theme("auto"), ..Default::default() };
        let expected = mermaid_rs_renderer::render_with_options(code, options.clone()).expect("render");
        let parsed = parse_mermaid_strict(code).expect("parse");
        let layout = compute_layout(&parsed.graph, &options.theme, &LayoutConfig::default());
        assert_eq!(render_svg(&layout, &options.theme, &LayoutConfig::default()), expected);
    }

    /// Diagrams of one kind and shape with about `n` edges. The shapes are the
    /// slowest ones found when measuring (see `estimated_layout_ms`).
    pub(crate) type Shape = (&'static str, fn(usize) -> String);

    fn diamonds(n: usize) -> String {
        let mut code = String::from("flowchart LR\n");
        for i in 0..n / 4 {
            code.push_str(&format!("D{i}[a] --> B{i}[b]\nD{i} --> C{i}[c]\nB{i} --> D{}\nC{i} --> D{}\n", i + 1, i + 1));
        }
        code
    }

    fn bipartite(n: usize) -> String {
        let side = ((n as f64).sqrt() as usize).max(1);
        let mut code = String::from("flowchart TD\n");
        for i in 0..side {
            for j in 0..side {
                code.push_str(&format!("A{i} --> B{j}\n"));
            }
        }
        code
    }

    fn complete(n: usize) -> String {
        let mut size = 3;
        while size * (size - 1) / 2 < n {
            size += 1;
        }
        let mut code = String::from("flowchart TD\n");
        for (count, (i, j)) in (0..size).flat_map(|i| (i + 1..size).map(move |j| (i, j))).enumerate() {
            if count >= n {
                break;
            }
            code.push_str(&format!("K{i} --> K{j}\n"));
        }
        code
    }

    fn fan(n: usize) -> String {
        (1..=n).fold(String::from("flowchart TD\n"), |code, i| code + &format!("R --> N{i}\n"))
    }

    fn tree(n: usize) -> String {
        (1..=n).fold(String::from("flowchart TD\n"), |code, i| code + &format!("N{} --> N{i}\n", (i - 1) / 3))
    }

    fn ring(n: usize) -> String {
        let nodes = (n / 3).max(4);
        let mut code = String::from("flowchart LR\n");
        for i in 0..nodes {
            code.push_str(&format!(
                "N{i}[Node {i}] -->|next| N{}\nN{i} -.->|skip| N{}\nN{} ==>|back| N{i}\n",
                (i + 1) % nodes,
                (i + 3) % nodes,
                (i + 2) % nodes
            ));
        }
        code
    }

    fn pipeline(n: usize) -> String {
        (0..n).fold(String::from("flowchart TD\n"), |code, i| code + &format!("N{i}[Step {i}] --> N{}\n", i + 1))
    }

    fn dense(kind: &'static str, arrow: &'static str, n: usize) -> String {
        let nodes = (n / 2).max(4);
        let mut code = format!("{kind}\n");
        for i in 0..nodes {
            code.push_str(&format!("N{i} {arrow} N{}\nN{i} {arrow} N{}\n", (i * 7 + 1) % nodes, (i * 13 + 5) % nodes));
        }
        code
    }

    pub(crate) fn class_dense(n: usize) -> String {
        dense("classDiagram", "-->", n)
    }

    fn state_dense(n: usize) -> String {
        dense("stateDiagram-v2", "-->", n)
    }

    fn er_dense(n: usize) -> String {
        let nodes = (n / 2).max(4);
        let mut code = String::from("erDiagram\n");
        for i in 0..nodes {
            code.push_str(&format!(
                "E{i} ||--o{{ E{} : a\nE{i} ||--o{{ E{} : b\n",
                (i * 7 + 1) % nodes,
                (i * 13 + 5) % nodes
            ));
        }
        code
    }

    fn requirements(n: usize) -> String {
        let mut code = String::from("requirementDiagram\n");
        for i in 0..=n {
            code.push_str(&format!("requirement r{i} {{\n id: {i}\n text: t{i}\n risk: high\n}}\n"));
        }
        for i in 1..=n {
            code.push_str(&format!("r{} - satisfies -> r{i}\n", (i * 7) % i));
        }
        code
    }

    fn packets(n: usize) -> String {
        (0..n).fold(String::from("packet\n"), |code, i| code + &format!("  {}-{}: \"F{i}\"\n", i * 4, i * 4 + 3))
    }

    pub(crate) fn messages(n: usize) -> String {
        let mut code = String::from("sequenceDiagram\n");
        for i in 0..10 {
            code.push_str(&format!("participant P{i}\n"));
        }
        for i in 0..n {
            code.push_str(&format!("P{} ->> P{}: message {i}\n", i % 10, (i * 3 + 1) % 10));
        }
        code
    }

    fn framed_messages(n: usize) -> String {
        let mut code = String::from("sequenceDiagram\n");
        for i in 0..10 {
            code.push_str(&format!("participant P{i}\n"));
        }
        for i in 0..n / 2 {
            code.push_str(&format!(
                "alt case {i}\nP{} ->> P{}: request {i}\nNote over P{}: note {i}\nelse other\nP{} -->> P{}: reply {i}\nend\n",
                i % 10,
                (i + 3) % 10,
                i % 10,
                (i + 3) % 10,
                i % 10
            ));
        }
        code
    }

    pub(crate) const SHAPES: &[Shape] = &[
        ("diamonds", diamonds),
        ("bipartite", bipartite),
        ("complete", complete),
        ("fan", fan),
        ("tree", tree),
        ("ring", ring),
        ("pipeline", pipeline),
        ("class", class_dense),
        ("state", state_dense),
        ("er", er_dense),
        ("requirements", requirements),
        ("packets", packets),
        ("messages", messages),
        ("framed messages", framed_messages),
    ];

    /// Whether the layout limit lets the diagram through.
    fn affordable(code: &str) -> bool {
        let parsed = parse_mermaid_strict(code).expect("parse");
        layout_is_affordable(code, &parsed.graph)
    }

    /// The most edges of a shape that the limit lets through.
    fn largest_affordable(make: fn(usize) -> String) -> usize {
        let mut n = 4;
        while n < 5000 && affordable(&make(n + n / 8 + 1)) {
            n += n / 8 + 1;
        }
        n
    }

    #[test]
    fn diagrams_at_the_limit_render_within_a_few_seconds() {
        let mut times = Vec::new();
        for &(name, make) in SHAPES {
            let n = largest_affordable(make);
            let code = make(n);
            let start = crate::cpu_time::Instant::now();
            // The library checks its own layout in debug builds (these tests)
            // and panics when a route for one of these contrived shapes grazes
            // a node; release builds, which ship, do not check, and the
            // bridge turns a panic into an error anyway. Time is what is
            // measured here.
            let result = match std::panic::catch_unwind(|| drawing(&code, "auto")) {
                Ok(result) => result,
                Err(panic) => {
                    let message = panic
                        .downcast_ref::<String>()
                        .map(String::as_str)
                        .or_else(|| panic.downcast_ref::<&str>().copied())
                        .unwrap_or_default();
                    assert!(message.contains("flowchart stage"), "{name}: {message}");
                    Err("diagram too large".to_owned())
                }
            };
            let took = start.elapsed();
            eprintln!("{name}: {n} edges, {} bytes, {took:?}", code.len());
            // (A very tall diagram can still be refused for its pixel count.)
            assert!(result.is_ok() || result.as_ref().err().map(String::as_str) == Some("diagram too large"), "{name}: {:?}", result.err());
            times.push((name, n, took.as_secs_f64()));
        }
        // About 1.5 s on the machine it was measured on; unbounded layouts
        // take minutes. Debug builds (`cargo test`) also run the library's
        // own layout checks and leave this crate unoptimised: 7 s on Windows
        // CI, 21 s for the slowest shape on a macOS Intel runner (some five
        // times slower than a desktop, where it takes 4 s). So the bound is
        // also relative to the shapes' median on the same machine: what it
        // catches is one shape whose layout runs away from the others.
        let mut sorted: Vec<f64> = times.iter().map(|&(_, _, took)| took).collect();
        sorted.sort_by(f64::total_cmp);
        let median = sorted[sorted.len() / 2];
        let limit = f64::max(if cfg!(debug_assertions) { 20.0 } else { 6.0 }, 6.0 * median);
        for (name, n, took) in times {
            assert!(took < limit, "{name} with {n} edges took {took:.1} s (median {median:.1} s)");
        }
    }

    #[test]
    fn slow_diagrams_are_refused_before_the_layout() {
        for &(name, make) in SHAPES {
            let code = make(1000);
            assert!(code.len() < MAX_SOURCE_BYTES, "{name}: {}", code.len());
            let start = crate::cpu_time::Instant::now();
            assert_eq!(drawing(&code, "auto").err().as_deref(), Some("diagram too large"), "{name}");
            assert!(start.elapsed().as_secs_f64() < 2.0, "{name} took {:?}", start.elapsed());
        }
    }

    #[test]
    fn a_300_node_flowchart_still_renders() {
        // A pipeline of 300 steps with a decision every tenth step.
        let mut code = String::from("flowchart TD\n");
        for i in 0..300 {
            if i % 10 == 9 {
                code.push_str(&format!("N{i}{{Check {i}?}} -->|yes| N{}[Step {}]\nN{i} -->|no| E{i}([Failed {i}])\n", i + 1, i + 1));
            } else {
                code.push_str(&format!("N{i}[Step {i}] --> N{}\n", i + 1));
            }
        }
        for renderer in RENDERERS {
            let start = crate::cpu_time::Instant::now();
            let d = drawing_by(renderer, &code, "auto", 0.0).unwrap_or_else(|e| panic!("{renderer:?}: {e}"));
            eprintln!(
                "{renderer:?}, 300 nodes: {} x {}, {} floats, {} shapes in {:?}",
                d.width,
                d.height,
                d.points.len(),
                d.shapes.len(),
                start.elapsed()
            );
            assert!(d.points.len() <= MAX_POINT_FLOATS);
            // About 3 s here, 6-7 s on GitHub's Intel Macs and more when one is
            // slow that day: the bound catches a layout that blows up (that takes
            // minutes; such diagrams are refused first, see the test above), not
            // a slow machine. As above, unoptimised builds get more time.
            let limit = if cfg!(debug_assertions) { 20.0 } else { 10.0 };
            assert!(start.elapsed().as_secs_f64() < limit, "{renderer:?} took {:?}", start.elapsed());
        }
    }

    #[test]
    fn ordinary_diagrams_are_not_limited() {
        // Mermaid's own medium-sized examples, a few dozen edges each.
        let flowchart = "flowchart LR\n A[Start] --> B{Is it?}\n B -->|Yes| C[OK]\n C --> D[Rethink]\n D --> B\n B -->|No| E[End]\n";
        assert!(affordable(flowchart));
        assert!(affordable(&pipeline(300)));
        assert!(affordable(&tree(60)));
        assert!(affordable(&messages(500)));
        assert!(affordable(&class_dense(100)));
        assert!(affordable("pie\n \"a\" : 1\n \"b\" : 2\n"));
        assert!(affordable(&format!("gantt\ndateFormat YYYY-MM-DD\n{}", "T :t, 2024-01-01, 1d\n".repeat(2000))));
    }

    #[test]
    fn many_participants_are_limited() {
        let participants = |n: usize| {
            (0..n).fold(String::from("sequenceDiagram\nP0 ->> P1: hi\n"), |code, i| code + &format!("participant P{i}\n"))
        };
        assert!(affordable(&participants(1500)));
        assert!(!affordable(&participants(4000)));
    }

    #[test]
    fn linear_kinds_are_limited_by_lines() {
        let journey = |tasks: usize| {
            (0..tasks).fold(String::from("journey\n title T\n section S\n"), |code, i| code + &format!(" Task {i}: 3: Me\n"))
        };
        assert!(affordable(&journey(2900)));
        assert!(!affordable(&journey(3100)));
    }
    // --- Text size ---

    const SIZED: &str = "flowchart LR\n  A[Start here] --> B[And then this]\n";

    fn size_of(renderer: Renderer, code: &str, font_size: f32) -> (f32, f32) {
        let d = super::drawing_by(renderer, code, "auto", font_size).unwrap_or_else(|e| panic!("{renderer:?}: {e}"));
        (d.width, d.height)
    }

    #[test]
    fn automatic_size_is_the_themes_own() {
        for r in RENDERERS {
            // 14 is the "Match app" theme's font size.
            assert_eq!(size_of(r, SIZED, 0.0), size_of(r, SIZED, 14.0), "{r:?}");
            // Nonsense counts as "automatic" too.
            for setting in [f32::NAN, -3.0, f32::INFINITY] {
                assert_eq!(size_of(r, SIZED, setting), size_of(r, SIZED, 0.0), "{r:?} {setting}");
            }
        }
    }

    #[test]
    fn a_bigger_text_size_gives_a_bigger_diagram() {
        for r in RENDERERS {
            let (w14, h14) = size_of(r, SIZED, 14.0);
            let (w28, h28) = size_of(r, SIZED, 28.0);
            // The boxes grow with the text, so the whole diagram does (not just
            // the text in the same boxes); padding and gaps do not, hence "over".
            assert!(w28 > 1.3 * w14, "{r:?}: {w28} vs {w14}");
            assert!(h28 > 1.2 * h14, "{r:?}: {h28} vs {h14}");
            assert!(size_of(r, SIZED, 10.0).0 < w14, "{r:?}");
        }
    }

    #[test]
    fn the_diagrams_own_init_line_overrides_the_setting() {
        let own = "%%{init: {'themeVariables': {'fontSize': '28px'}}}%%\n".to_owned() + SIZED;
        for r in RENDERERS {
            let plain = size_of(r, SIZED, 28.0);
            for setting in [0.0, 10.0, 14.0, 40.0] {
                assert_eq!(size_of(r, &own, setting), plain, "{r:?} setting {setting}");
            }
        }
    }

    #[test]
    fn init_font_sizes_are_read_in_every_form() {
        for r in RENDERERS {
            let plain = size_of(r, SIZED, 24.0);
            for value in ["24", "\"24\"", "'24px'", "\" 24 px \"", "'18pt'", "24.0"] {
                let code = format!("%%{{init: {{'themeVariables': {{'fontSize': {value}}}}}}}%%\n{SIZED}");
                assert_eq!(size_of(r, &code, 0.0), plain, "{r:?} {value}");
            }
        }
    }

    #[test]
    fn unusable_init_font_sizes_fall_back_to_the_setting() {
        for r in RENDERERS {
            let setting = size_of(r, SIZED, 20.0);
            for value in ["'big'", "'-5px'", "0", "'1em'", "true", "null", "[]", "{}", "'NaNpx'"] {
                let code = format!("%%{{init: {{'themeVariables': {{'fontSize': {value}}}}}}}%%\n{SIZED}");
                assert_eq!(size_of(r, &code, 20.0), setting, "{r:?} {value}");
            }
            // Another variable, or no theme variables at all, changes nothing.
            let other = format!("%%{{init: {{'themeVariables': {{'primaryColor': '#ff0000'}}}}}}%%\n{SIZED}");
            assert_eq!(size_of(r, &other, 20.0), setting, "{r:?}");
            let flowchart_only = format!("%%{{init: {{'flowchart': {{'curve': 'basis'}}}}}}%%\n{SIZED}");
            assert_eq!(size_of(r, &flowchart_only, 20.0), setting, "{r:?}");
        }
    }

    #[test]
    fn the_drawing_tells_its_text_size() {
        // The app keeps a wide diagram's text readable by it (see
        // RenderedBlock: a diagram is not shrunk below a text size).
        for r in RENDERERS {
            let text_size = |code: &str, setting: f32| super::drawing_by(r, code, "auto", setting).expect("render").font_size;
            assert_eq!(text_size(SIZED, 0.0), 14.0, "{r:?}");
            assert_eq!(text_size(SIZED, 24.0), 24.0, "{r:?}");
            let own = "%%{init: {'themeVariables': {'fontSize': '28px'}}}%%\n".to_owned() + SIZED;
            assert_eq!(text_size(&own, 18.0), 28.0, "{r:?}");
        }
    }

    #[test]
    fn text_sizes_stay_within_limits() {
        assert_eq!(effective_font_size(0.0, None, 14.0), 14.0);
        assert_eq!(effective_font_size(18.0, None, 14.0), 18.0);
        assert_eq!(effective_font_size(1.0, None, 14.0), MIN_FONT_SIZE);
        assert_eq!(effective_font_size(1e9, None, 14.0), MAX_FONT_SIZE);
        let init = serde_json::json!({"themeVariables": {"fontSize": "1e9px"}});
        assert_eq!(effective_font_size(18.0, Some(&init), 14.0), MAX_FONT_SIZE);
        let init = serde_json::json!({"themeVariables": {"fontSize": 20}});
        assert_eq!(effective_font_size(0.0, Some(&init), 14.0), 20.0);
        // A huge size in a diagram is a modest picture, not a hang.
        let huge = "%%{init: {'themeVariables': {'fontSize': '99999999px'}}}%%\n".to_owned() + SIZED;
        for r in RENDERERS {
            assert!(size_of(r, &huge, 0.0).0 < 4000.0, "{r:?}");
        }
    }
}
