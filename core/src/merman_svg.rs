//! Mermaid diagrams laid out by merman, with Mermaid's own Dagre layout:
//! the look of Mermaid 11 (slanted curved edges, each label on its edge).
//! merman writes SVG that usvg can draw (`SvgPipeline::resvg_safe`), with
//! text measured here, in the fonts it will be drawn with (text_width.rs).
//! mermaid.rs checks and draws that SVG as it does any diagram's.

use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use merman::svg::{
    DeterministicTextMeasurer, MeasurementProfileId, NativeMathFallbackPolicy, SvgPipeline, TextMeasurementPolicy,
    TextMeasurementProfile, TextMeasurementProfileIdentity, TextStyle,
};
use merman::{
    MermaidEngine, OperationControl, RenderError, RenderOutput, RenderRequest, Renderer, SourcePresentationConfig,
    SvgEnvironment, SvgRequest,
};

use crate::text_width;

/// The longest a diagram may take: merman (parsing, layout and SVG) and
/// the steps after it (usvg reading the SVG, the shapes: see `Stop` in
/// mermaid.rs), as long as the old renderer's layouts were allowed
/// (`MAX_LAYOUT_MS` in mermaid.rs). merman's own limits on work (500
/// flowchart edges, layout work units, SVG size) refuse most slow diagrams
/// long before; this is the last resort. merman checks the time as it goes
/// and stops, and so do the steps after it.
pub(crate) const DEADLINE: Duration = Duration::from_millis(1500);

const TOO_LARGE: &str = "diagram too large";
/// What a render called off by the app gives (never shown: see lib.rs).
pub(crate) const CANCELLED: &str = "cancelled";

/// A diagram's colours, background and text size, from the user's theme
/// setting (and the diagram's own choice of theme).
struct Look {
    /// Mermaid's theme name.
    theme: &'static str,
    /// Colours for `themeVariables`, over the theme's.
    variables: &'static [(&'static str, &'static str)],
    /// What the diagram is drawn on: `None` for nothing (the page shows
    /// through), as for "Match app".
    background: Option<u32>,
    /// Text size (diagram units) when neither the setting nor the diagram
    /// gives one.
    font_size: f32,
}

/// "Match app" (and an unknown name): the light look of the app's pages,
/// slate on white, transparent, as mermaid-rs-renderer's "modern" theme
/// drew it.
const MODERN: &[(&str, &str)] = &[
    ("primaryColor", "#F8FAFC"),
    ("primaryTextColor", "#0F172A"),
    ("primaryBorderColor", "#94A3B8"),
    ("secondaryColor", "#E2E8F0"),
    ("tertiaryColor", "#FFFFFF"),
    ("lineColor", "#64748B"),
    ("textColor", "#0F172A"),
    ("mainBkg", "#F8FAFC"),
    ("nodeBorder", "#94A3B8"),
    ("clusterBkg", "#F1F5F9"),
    ("clusterBorder", "#CBD5E1"),
    ("edgeLabelBackground", "#FFFFFF"),
    ("titleColor", "#0F172A"),
    ("actorBkg", "#F8FAFC"),
    ("actorBorder", "#94A3B8"),
    ("actorTextColor", "#0F172A"),
    ("actorLineColor", "#64748B"),
    ("signalColor", "#334155"),
    ("signalTextColor", "#0F172A"),
    ("labelBoxBkgColor", "#F8FAFC"),
    ("labelBoxBorderColor", "#94A3B8"),
    ("labelTextColor", "#0F172A"),
    ("loopTextColor", "#0F172A"),
    ("noteBkgColor", "#FFF7ED"),
    ("noteBorderColor", "#FDBA74"),
    ("noteTextColor", "#0F172A"),
    ("activationBkgColor", "#E2E8F0"),
    ("activationBorderColor", "#94A3B8"),
];

fn look(name: &str) -> Look {
    let named = |theme, background| Look { theme, variables: &[], background: Some(background), font_size: 16.0 };
    match name.trim().to_ascii_lowercase().as_str() {
        "base" => named("base", 0xffff_ffff),
        "default" | "mermaid" => named("default", 0xffff_ffff),
        "forest" => named("forest", 0xffff_ffff),
        "neutral" => named("neutral", 0xffff_ffff),
        "dark" => named("dark", 0xff33_3333),
        _ => Look { theme: "base", variables: MODERN, background: None, font_size: 14.0 },
    }
}

/// The site configuration: Mermaid's defaults but for the look, the font,
/// Dagre for every kind of diagram (Mermaid 12 lays flowcharts, state,
/// class, ER and requirement diagrams out with ELK by default), and text
/// size and font that a diagram cannot change (`secure`), so that the text
/// is measured and drawn in the bundled font at the size the app chose.
fn site_config(look: &Look, own_theme: bool, font_size: f32) -> SourcePresentationConfig {
    let family = crate::mermaid::FONT_FAMILY;
    let mut variables = serde_json::Map::new();
    if !own_theme {
        for (name, value) in look.variables {
            variables.insert((*name).to_owned(), (*value).into());
        }
    }
    variables.insert("fontFamily".to_owned(), family.into());
    variables.insert("fontSize".to_owned(), format!("{font_size}px").into());
    let mut secure: Vec<serde_json::Value> = merman::default_site_config()
        .as_value()
        .get("secure")
        .and_then(serde_json::Value::as_array)
        .cloned()
        .unwrap_or_default();
    secure.extend(["fontSize", "fontFamily"].map(serde_json::Value::from));
    SourcePresentationConfig::from_value(serde_json::json!({
        "theme": look.theme,
        "look": "classic",
        "layout": "dagre",
        "fontFamily": family,
        "fontSize": font_size,
        "themeVariables": variables,
        // Mermaid 11's sizes: labels wrap at 200 pixels, boxes fit their
        // labels. (Mermaid 12 wraps at 120 and makes boxes at least 120
        // wide, so at a large text size every label wraps.)
        "flowchart": { "wrappingWidth": 200, "minNodeWidth": 0 },
        "state": { "wrappingWidth": 200, "minNodeWidth": 0 },
        "secure": secure,
    }))
}

/// Whether a diagram's settings ask for dark colours (`darkMode` in its
/// theme variables).
fn dark_mode(own: &serde_json::Value) -> bool {
    own.get("themeVariables").and_then(|v| v.get("darkMode")).is_some_and(|v| v.as_bool() == Some(true))
}

/// `config`, with `keys` added to what a diagram cannot set (`secure`).
fn lock(config: SourcePresentationConfig, keys: &[&str]) -> SourcePresentationConfig {
    let mut value = config.as_value().clone();
    if let Some(secure) = value.get_mut("secure").and_then(serde_json::Value::as_array_mut) {
        secure.extend(keys.iter().map(|key| serde_json::Value::from(*key)));
    }
    SourcePresentationConfig::from_value(value)
}

/// Text widths as they will be drawn: in the font and weight asked for.
/// Text larger than any diagram may draw (a diagram's own `style` line can
/// ask for 1e40 px, past f32's range) sets `oversized`: merman's layout of
/// it fails, or is refused afterwards, anyway.
fn measurement(oversized: Arc<AtomicBool>) -> TextMeasurementPolicy {
    let measurer = DeterministicTextMeasurer::default().with_width_callback(move |text: &str, style: &TextStyle| {
        let family = style.font_family.as_deref().filter(|f| !f.trim().is_empty());
        if !(style.font_size <= f64::from(crate::mermaid::MAX_DRAWN_FONT_SIZE)) {
            oversized.store(true, Ordering::Relaxed);
        }
        let width = text_width::text_width(
            text,
            style.font_size as f32,
            family.unwrap_or(crate::mermaid::FONT_FAMILY),
            text_width::css_weight(style.font_weight.as_deref()),
        );
        f64::from(width)
    });
    let identity = TextMeasurementProfileIdentity::new(
        MeasurementProfileId::new("visual-notepad.bundled-fonts").expect("a valid id"),
        "1".to_owned(),
    )
    .expect("a valid identity");
    TextMeasurementPolicy::uniform(TextMeasurementProfile::new(identity, measurer))
}

/// What merman's error means to the user: "diagram too large" for its
/// limits and the deadline, else its own message.
fn error_text(error: RenderError) -> String {
    match error {
        RenderError::ResourceLimitExceeded(_) | RenderError::Cancelled(_) => TOO_LARGE.to_owned(),
        // Mermaid's `maxEdges` (500) is checked by the parser.
        other if other.to_string().contains("edge limit exceeded") => TOO_LARGE.to_owned(),
        other => other.to_string(),
    }
}

/// How long a diagram may take: `DEADLINE`, unless the app's tests set
/// another (`set_time_limit_ms`).
#[cfg(not(test))]
pub(crate) fn time_allowed() -> Option<Duration> {
    match TIME_LIMIT_MS.load(std::sync::atomic::Ordering::Relaxed) {
        0 => Some(DEADLINE),
        ms => Some(Duration::from_millis(ms)),
    }
}

/// For the app's tests: the time a diagram may take from now on, in
/// milliseconds; 0 for `DEADLINE`. (The crate's own tests use
/// `TEST_DEADLINE`.)
static TIME_LIMIT_MS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

pub(crate) fn set_time_limit_ms(ms: u32) {
    TIME_LIMIT_MS.store(u64::from(ms), std::sync::atomic::Ordering::Relaxed);
}

#[cfg(test)]
thread_local! {
    /// In tests, no time limit unless a test sets one for its thread: what
    /// a diagram looks like must not depend on how busy the machine is.
    pub(crate) static TEST_DEADLINE: std::cell::Cell<Option<Duration>> = const { std::cell::Cell::new(None) };
}

#[cfg(test)]
pub(crate) fn time_allowed() -> Option<Duration> {
    TEST_DEADLINE.get()
}

/// A control for one of merman's passes: called off with `cancel`, and
/// stopped at `deadline` (none: no limit); "too large" when the deadline has
/// passed.
fn control(deadline: Option<Instant>, cancel: &OperationControl) -> Result<OperationControl, String> {
    if cancel.is_cancelled() {
        return Err(CANCELLED.to_owned());
    }
    let control = cancel.child();
    let Some(deadline) = deadline else { return Ok(control) };
    let left = deadline.checked_duration_since(Instant::now()).filter(|left| !left.is_zero());
    left.map(|left| control.with_deadline(left)).ok_or_else(|| TOO_LARGE.to_owned())
}

/// `result`, with any failure "too large" once `deadline` has passed: merman
/// can report being stopped as another error (a requirement diagram stopped
/// at the deadline gave "invalid semantic model: Requirement divider
/// terminal emission failed").
fn past_deadline<T>(result: Result<T, String>, deadline: Option<Instant>) -> Result<T, String> {
    match result {
        Err(error) if error != TOO_LARGE && deadline.is_some_and(|deadline| Instant::now() >= deadline) => {
            Err(TOO_LARGE.to_owned())
        }
        other => other,
    }
}

/// `result`, "cancelled" if `cancel` is, else as `past_deadline` makes it.
fn stopped<T>(result: Result<T, String>, deadline: Option<Instant>, cancel: &OperationControl) -> Result<T, String> {
    if cancel.is_cancelled() { Err(CANCELLED.to_owned()) } else { past_deadline(result, deadline) }
}

/// Most relations a class, state or ER diagram may have. Their layout in
/// merman does not stop at the deadline all the way through: measured
/// (debug build), 1000 relations are refused by merman's own limits in under
/// half a second, but 4600 took 5.6 s with the deadline set. merman refuses
/// most diagrams of that kind from about 800 relations by itself; a few it
/// would still draw past 1000 (many relations among few classes or states,
/// e.g. 1001 between two: 0.15–0.7 s) are refused here too. Real diagrams
/// that large are rare; the bound on the worker's time matters more.
const MAX_RELATIONS: usize = 1000;

/// The diagram's own settings (`%%{init: …}%%` lines and front matter), as
/// merman reads them; "too large" for a diagram past `MAX_RELATIONS`.
fn own_config(code: &str, deadline: Option<Instant>, cancel: &OperationControl) -> Result<serde_json::Value, String> {
    use merman::model::SemanticDiagramModel as Model;
    let artifact = match Renderer::new().parse_semantic(code, control(deadline, cancel)?) {
        Ok(Some(artifact)) => artifact,
        Ok(None) => return Err(String::from("no Mermaid diagram")),
        Err(error) => return Err(error_text(error)),
    };
    let relations = match artifact.model() {
        Model::Class(class) => class.relations.len(),
        Model::State(state) => state.edges.len(),
        Model::Er(er) => er.relationships.len(),
        _ => 0,
    };
    if relations > MAX_RELATIONS {
        return Err(TOO_LARGE.to_owned());
    }
    Ok(artifact.metadata().config.as_value().clone())
}

/// A Mermaid diagram as SVG for usvg, with the text size it was drawn with
/// and the background it is to be drawn on (ARGB). `theme_name` and
/// `font_size` are the user's settings (see `mermaid::drawing`).
#[cfg(test)]
pub(crate) fn svg(code: &str, theme_name: &str, font_size: f32) -> Result<(String, f32, Option<u32>), String> {
    svg_for(code, theme_name, font_size, false, &OperationControl::new())
}

/// When a render that starts now must be done by: `DEADLINE` from now.
pub(crate) fn deadline() -> Option<Instant> {
    #[cfg(test)]
    crate::mermaid::tests::CALLS.with_borrow_mut(|calls| calls.push("deadline"));
    time_allowed().map(|allowed| Instant::now() + allowed)
}

/// `svg`, `on_paper` (for printing: a diagram that picks the dark theme
/// itself is drawn in the default one, as the caller does for the setting),
/// and called off when `cancel` is (then "cancelled", soon: merman stops at
/// its next check).
#[cfg(test)]
pub(crate) fn svg_for(
    code: &str,
    theme_name: &str,
    font_size: f32,
    on_paper: bool,
    cancel: &OperationControl,
) -> Result<(String, f32, Option<u32>), String> {
    svg_until(code, theme_name, font_size, on_paper, cancel, deadline())
}

/// `svg_for`, stopped at `deadline` (as "too large"; none: no limit).
pub(crate) fn svg_until(
    code: &str,
    theme_name: &str,
    font_size: f32,
    on_paper: bool,
    cancel: &OperationControl,
    deadline: Option<Instant>,
) -> Result<(String, f32, Option<u32>), String> {
    let own = stopped(own_config(code, deadline, cancel), deadline, cancel)?;
    // A diagram that picks its own theme gets that theme's colours,
    // background and text size; on paper, not the dark one.
    let mut own_theme = own.get("theme").and_then(serde_json::Value::as_str);
    let darkened = on_paper && (own_theme.is_some_and(|t| t.trim().eq_ignore_ascii_case("dark")) || dark_mode(&own));
    if darkened {
        own_theme = Some("default");
    }
    let look = look(own_theme.unwrap_or(theme_name));
    let font_size = crate::mermaid::effective_font_size(font_size, Some(&own), look.font_size);
    let mut config = site_config(&look, own_theme.is_some(), font_size);
    if darkened {
        // The diagram's own choice is kept from it.
        config = lock(config, &["theme", "darkMode"]);
    }
    let svg = stopped(render(code, config, control(deadline, cancel)?), deadline, cancel)?;
    Ok((svg, font_size, look.background))
}

/// Added to merman's stylesheet: Gantt charts' grid lines are D3 axis lines
/// drawn in `currentColor` (in a browser, the page's text colour; in usvg,
/// black), in ticks that Mermaid's CSS gives the theme's grid colour, which
/// they take. (merman refuses CSS from its host unless its "raw theme CSS"
/// lane is turned on; one fixed rule added here is narrower.)
const GRID_LINES_CSS: &str = ".grid .tick line{stroke:inherit;}</style>";

/// The SVG merman makes of `code` with `config`, under `control`.
fn render(code: &str, config: SourcePresentationConfig, control: OperationControl) -> Result<String, String> {
    let renderer = Renderer::new().with_presentation_engine(MermaidEngine::new().with_site_config(config));
    let oversized = Arc::new(AtomicBool::new(false));
    let request = SvgRequest {
        // Formulas (`$$…$$`) drawn by RaTeX, as paths.
        environment: SvgEnvironment::deterministic()
            .with_text_measurement_policy(measurement(oversized.clone()))
            .with_compiled_math_renderer(),
        // A formula RaTeX cannot draw (a mistake, or past its limits) shows
        // its source as text; the rest of the diagram is drawn.
        pipeline: Some(
            SvgPipeline::resvg_safe().with_native_math_fallback(NativeMathFallbackPolicy::FallbackToSourceText),
        ),
        ..Default::default()
    };
    let result = renderer.render(RenderRequest::svg(code, control, request));
    if oversized.load(Ordering::Relaxed) {
        return Err(TOO_LARGE.to_owned());
    }
    match result {
        Ok(RenderOutput::Svg(Some(svg))) => Ok(svg.svg().replacen("</style>", GRID_LINES_CSS, 1)),
        Ok(_) => Err(String::from("no Mermaid diagram")),
        Err(error) => Err(error_text(error)),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mermaid::tests::{KINDS, SHAPES, chain, class_dense, messages, paint_drawing, with_markup};
    use crate::mermaid::{Renderer, drawing_by};
    use kurbo::{ParamCurve, ParamCurveNearest};
    use resvg::usvg::roxmltree;

    fn svg_of(code: &str, theme: &str) -> String {
        svg(code, theme, 0.0).unwrap_or_else(|e| panic!("{e}: {code}")).0
    }

    fn parse(svg: &str) -> roxmltree::Document<'_> {
        roxmltree::Document::parse_with_options(svg, roxmltree::ParsingOptions { allow_dtd: true, ..Default::default() })
            .expect("xml")
    }

    /// A CSS declaration from a `style` attribute.
    fn style<'a>(node: &roxmltree::Node<'a, '_>, property: &str) -> Option<&'a str> {
        node.attribute("style")?.split(';').find_map(|d| {
            let (name, value) = d.split_once(':')?;
            (name.trim() == property).then_some(value.trim())
        })
    }

    /// Where a `translate(x, y)` transform moves to.
    fn translation(node: &roxmltree::Node) -> (f64, f64) {
        let transform = node.attribute("transform").unwrap_or_default();
        let inner = transform.trim().strip_prefix("translate(").and_then(|t| t.strip_suffix(')')).unwrap_or("0,0");
        let mut numbers = inner.split(|c: char| c == ',' || c.is_whitespace()).filter(|n| !n.is_empty());
        let mut next = || numbers.next().and_then(|n| n.parse().ok()).unwrap_or(0.0);
        (next(), next())
    }

    /// Every label merman draws by reference fits the viewport it is
    /// clipped to, as text_width measures it in the face it is drawn with:
    /// no letter is cut off (bold titles lost their last one when bold was
    /// measured as regular). Gives how many lines were checked.
    fn labels_fit(svg: &str) -> usize {
        let doc = parse(svg);
        let mut checked = 0;
        for label in doc.descendants().filter(|n| n.attribute("id").is_some_and(|id| id.contains("foreignobject-label"))) {
            let Some(viewport) = label.children().find(|n| n.has_tag_name("svg")) else { continue };
            let width: f64 = viewport.attribute("width").and_then(|w| w.parse().ok()).expect("label width");
            for text in viewport.descendants().filter(|n| n.has_tag_name("text")) {
                let content: String = text.descendants().filter(|n| n.is_text()).filter_map(|n| n.text()).collect();
                let size: f32 = style(&text, "font-size").and_then(|s| s.trim_end_matches("px").parse().ok()).unwrap_or(16.0);
                let family = style(&text, "font-family").unwrap_or(crate::mermaid::FONT_FAMILY).replace("&quot;", "\"");
                let weight = text_width::css_weight(style(&text, "font-weight"));
                let measured = f64::from(text_width::text_width(&content, size, &family, weight));
                assert!(measured <= width + 0.5, "{content:?} ({weight}): {measured} in {width}");
                checked += 1;
            }
        }
        checked
    }

    /// The diagram drawn as the app draws it (its shapes), twice as large,
    /// saved to `$VN_MERMAID_PNG_DIR/<name>.png` when that is set.
    fn save_png(name: &str, code: &str, theme: &str) {
        let d = drawing_by(Renderer::Merman, code, theme, 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
        assert!(d.width > 0.0 && d.height > 0.0 && !d.shapes.is_empty(), "{name}");
        if let Some(dir) = std::env::var_os("VN_MERMAID_PNG_DIR") {
            let dir = std::path::PathBuf::from(dir);
            std::fs::create_dir_all(&dir).expect("png dir");
            let mut pixmap = paint_drawing(&d, 2.0);
            if theme == "auto" {
                // (Transparent: on white, as the page shows it.)
                let mut white = resvg::tiny_skia::Pixmap::new(pixmap.width(), pixmap.height()).expect("pixmap");
                white.fill(resvg::tiny_skia::Color::WHITE);
                white.draw_pixmap(0, 0, pixmap.as_ref(), &Default::default(), resvg::tiny_skia::Transform::identity(), None);
                pixmap = white;
            }
            pixmap.save_png(dir.join(format!("{name}.png"))).expect("save");
        }
    }

    pub(crate) const TREE: &str = "flowchart TD
    S0[\"s0: parent count = 100\"] -->|\"left: 70 visits\"| S1[\"s1: parent count = 69\"]
    S0 -->|\"right: 30 visits\"| S2[\"s2: parent count = 29\"]
    S1 -->|\"left: 45 visits\"| S3[\"s3\"]
    S1 -->|\"right: 24 visits\"| S4[\"s4\"]
    S2 -->|\"left: 20 visits\"| S5[\"s5\"]
    S2 -->|\"right: 9 visits\"| S6[\"s6\"]
";

    /// The labeled tree in Mermaid 11's look: each edge leaves its parent
    /// slanted toward its child, curves into it, and carries its label (no
    /// quotes) across it, halfway between the two ranks; children sit a rank below their parent, and
    /// no label is clipped or overlaps another.
    #[test]
    fn tree_labels_sit_on_their_slanted_edges() {
        for theme in ["auto", "dark"] {
            let svg = svg_of(TREE, theme);
            let doc = parse(&svg);
            let data_id = |n: &roxmltree::Node, id: &str| n.attribute("data-id") == Some(id);
            let node_at = |id: &str| {
                let node = doc.descendants().find(|n| n.has_tag_name("g") && data_id(n, id) && n.attribute("data-et") == Some("node"));
                translation(&node.unwrap_or_else(|| panic!("node {id}")))
            };
            let mut label_boxes = Vec::new();
            for (from, to, label) in [
                ("S0", "S1", "left: 70 visits"),
                ("S0", "S2", "right: 30 visits"),
                ("S1", "S3", "left: 45 visits"),
                ("S1", "S4", "right: 24 visits"),
                ("S2", "S5", "left: 20 visits"),
                ("S2", "S6", "right: 9 visits"),
            ] {
                let edge_id = format!("L_{from}_{to}_0");
                let path = doc
                    .descendants()
                    .find(|n| n.has_tag_name("path") && data_id(n, &edge_id))
                    .unwrap_or_else(|| panic!("edge {edge_id}"));
                let bez = kurbo::BezPath::from_svg(path.attribute("d").expect("d")).expect("path data");
                let mut points = Vec::new();
                kurbo::flatten(&bez, 0.1, |el| match el {
                    kurbo::PathEl::MoveTo(p) | kurbo::PathEl::LineTo(p) => points.push(p),
                    _ => {}
                });
                let (start, end) = (points[0], *points.last().unwrap());
                // Slanted: the edge ends well to the side of where it starts.
                assert!((end.x - start.x).abs() > 20.0, "{edge_id} is not slanted: {start:?} to {end:?}");
                // From parent down to child.
                let (parent, child) = (node_at(from), node_at(to));
                assert!(child.1 > parent.1 + 50.0, "{to} is not below {from}");
                assert!(start.y < end.y && (end.x - child.0).abs() < 1.0 && (start.x - parent.0).abs() < 150.0, "{edge_id}");
                // The label: centred on the edge, near the middle of its length.
                let group = doc
                    .descendants()
                    .find(|n| n.has_tag_name("g") && n.attribute("class") == Some("edgeLabel") && n.children().any(|c| data_id(&c, &edge_id)))
                    .unwrap_or_else(|| panic!("label of {edge_id}"));
                let centre = kurbo::Point::from(translation(&group));
                let lengths: Vec<f64> = points.windows(2).map(|w| w[0].distance(w[1])).collect();
                let total: f64 = lengths.iter().sum();
                let (mut along, mut nearest, mut at) = (0.0, f64::MAX, 0.0);
                for (segment, length) in points.windows(2).zip(&lengths) {
                    let line = kurbo::Line::new(segment[0], segment[1]);
                    let t = line.nearest(centre, 0.01).t;
                    let distance = line.eval(t).distance(centre);
                    if distance < nearest {
                        (nearest, at) = (distance, along + t * length);
                    }
                    along += length;
                }
                // On the edge: Mermaid's curve (a B-spline through the
                // label's point as a control point) crosses the label's box.
                assert!(nearest < 12.0, "{label}: {nearest} from its edge");
                // Halfway between the ranks, where Mermaid puts it (the
                // edge's length is not split evenly: it bends there).
                let middle = (start.y + end.y) / 2.0;
                assert!((centre.y - middle).abs() <= 0.15 * (end.y - start.y), "{label}: at {} between {} and {}", centre.y, start.y, end.y);
                assert!(at > 0.0 && at < total, "{label}");
                let text: String = doc
                    .descendants()
                    .filter(|n| n.has_tag_name("text") && n.descendants().filter(|t| t.is_text()).filter_map(|t| t.text()).collect::<String>() == label)
                    .map(|_| label.to_owned())
                    .collect();
                assert_eq!(text, label, "{label} drawn without quotes");
                let width = f64::from(text_width::text_width(label, 14.0, crate::mermaid::FONT_FAMILY, 400));
                label_boxes.push(kurbo::Rect::from_center_size(centre, (width, 20.0)));
            }
            for (i, a) in label_boxes.iter().enumerate() {
                for b in &label_boxes[i + 1..] {
                    assert!(a.intersect(*b).area() == 0.0, "labels overlap: {a:?} {b:?}");
                }
            }
            assert!(labels_fit(&svg) >= 13);
            save_png(&format!("tree-{theme}"), TREE, theme);
        }
    }

    const LOSS: &str = "flowchart TD
  S[State s] --> E[Shared encoder]
  E --> P[Policy prediction p]
  E --> V[Value prediction v]
  T[MCTS policy target] --> CE[Cross-entropy]
  P --> CE
  V --> SE[Squared error]
  R[Observed return target] --> SE
  CE --> L[Weighted total loss]
  SE --> L
  L2[L2 parameter penalty] --> L
";

    /// The loss function (core/tests/mermaid_layout.rs): each source sits
    /// one rank above its target, as Mermaid puts it (what the vendored
    /// renderer's first patch does by hand), not in the top rank.
    #[test]
    fn sources_sit_one_rank_above_their_targets() {
        let svg = svg_of(LOSS, "auto");
        let doc = parse(&svg);
        let y = |id: &str| {
            let node = doc.descendants().find(|n| n.attribute("data-et") == Some("node") && n.attribute("data-id") == Some(id));
            translation(&node.unwrap_or_else(|| panic!("{id}"))).1
        };
        assert_eq!(y("T"), y("P"), "T beside P, above CE");
        assert_eq!(y("R"), y("V"), "R beside V, above SE");
        assert_eq!(y("L2"), y("CE"), "L2 beside CE, above L");
        assert!(y("S") < y("E") && y("E") < y("P") && y("P") < y("CE") && y("CE") < y("L"));
        labels_fit(&svg);
        save_png("loss", LOSS, "auto");
    }

    const SUBGRAPHS: &str = "flowchart TD
  A[Start] --> B{Valid?}
  B -->|yes| C
  B -->|no| X[Reject]
  subgraph Build[Build stage]
    direction LR
    C[Compile] --> D[Link] --> E[Package]
  end
  subgraph Test[Test stage]
    F[Unit tests] --> G[Integration tests]
  end
  E --> F
  G --> H[(Release store)]
  X --> H
";

    const OWN_DIRECTION: &str = "flowchart TD
  A[Source] --> Side
  subgraph Side[Side by side]
    direction LR
    X[One] --> Y[Two] --> Z[Three]
  end
  Side --> B[Sink]
";

    /// Subgraphs are drawn as boxes with their titles around their nodes.
    /// One with its own direction keeps it when no edge leaves it from
    /// inside; when one does, Mermaid ignores the direction (documented
    /// rule), and so does merman.
    #[test]
    fn subgraphs_and_their_direction() {
        for (name, code) in [("subgraphs", SUBGRAPHS), ("subgraph-direction", OWN_DIRECTION)] {
            let svg = svg_of(code, "auto");
            let doc = parse(&svg);
            let text: Vec<String> = doc.descendants().filter(|n| n.has_tag_name("text")).map(|n| n.descendants().filter(|t| t.is_text()).filter_map(|t| t.text()).collect()).collect();
            let clusters = doc.descendants().filter(|n| n.attribute("class").is_some_and(|c| c.split(' ').any(|c| c == "cluster"))).count();
            assert!(clusters >= 1, "{name}: no subgraph box");
            if name == "subgraphs" {
                assert!(text.iter().any(|t| t == "Build stage") && text.iter().any(|t| t == "Test stage"), "{name}: {text:?}");
            } else {
                let at = |id: &str| {
                    let node = doc.descendants().find(|n| n.attribute("data-et") == Some("node") && n.attribute("data-id") == Some(id));
                    translation(&node.unwrap_or_else(|| panic!("{id}")))
                };
                // Left to right inside a top-down chart.
                let (x, y, z) = (at("X"), at("Y"), at("Z"));
                assert!((x.1 - y.1).abs() < 1.0 && (y.1 - z.1).abs() < 1.0 && x.0 < y.0 && y.0 < z.0, "{x:?} {y:?} {z:?}");
                assert!(at("A").1 < x.1 && x.1 < at("B").1);
            }
            labels_fit(&svg);
            save_png(name, code, "auto");
        }
    }

    const STATE: &str = "stateDiagram-v2
  [*] --> Idle
  Idle --> Running : start
  state Running {
    [*] --> Loading
    Loading --> Ready : loaded
    Ready --> Loading : reload
  }
  Running --> Idle : stop
  Running --> [*] : quit
  note right of Idle : waits for a job
  note left of Running
    two sub-states
  end note
";
    const CLASS: &str = "classDiagram
  class Animal {
    +String name
    +int age
    +makeSound() void
  }
  class Dog {
    +fetch() bool
  }
  class Cat
  Animal <|-- Dog
  Animal <|-- Cat
  Dog \"1\" --> \"*\" Toy : plays with
  class Toy {
    +String kind
  }
";
    const ER: &str = "erDiagram
  CUSTOMER ||--o{ ORDER : places
  ORDER ||--|{ LINE_ITEM : contains
  PRODUCT ||--o{ LINE_ITEM : \"ordered in\"
  CUSTOMER {
    string name
    string email PK
  }
  ORDER {
    int id PK
    date placed
  }
";
    pub(crate) const REQUIREMENT: &str = "requirementDiagram
  requirement fast_render {
    id: 1
    text: Diagrams render within one second.
    risk: medium
    verifymethod: test
  }
  element renderer {
    type: module
  }
  element bench {
    type: test suite
  }
  renderer - satisfies -> fast_render
  bench - verifies -> fast_render
";
    const SEQUENCE: &str = "sequenceDiagram
  participant U as User
  participant A as App
  participant C as Core
  U->>A: Open document
  A->>C: Parse diagram
  activate C
  C-->>A: Shapes
  deactivate C
  Note over A,C: layout happens off the GUI thread
  alt too large
    A->>U: Show placeholder
  else fine
    A->>U: Draw diagram
  end
";
    const PIE: &str = "pie title Time spent
  \"Layout\" : 45
  \"Parsing\" : 15
  \"Drawing\" : 40
";
    const GANTT: &str = "gantt
  title Release plan
  dateFormat YYYY-MM-DD
  section Core
  Spike           :done, a1, 2026-12-01, 5d
  Integrate       :active, a2, after a1, 7d
  section App
  Settings UI     :b1, after a1, 4d
  Release         :milestone, after a2, 0d
";

    /// The text of every `text` element.
    fn texts(svg: &str) -> Vec<String> {
        let doc = parse(svg);
        doc.descendants()
            .filter(|n| n.has_tag_name("text"))
            .map(|n| n.descendants().filter(|t| t.is_text()).filter_map(|t| t.text()).collect::<String>().trim().to_owned())
            .collect()
    }

    /// A Gantt chart's grid lines are in the theme's grid colour (light
    /// grey), in every theme, as Mermaid's CSS means them: not black, which
    /// they came out as through usvg. Gives the PNGs to look at too.
    #[test]
    fn gantt_grid_lines_take_the_themes_colour() {
        fn thin_strokes(group: &resvg::usvg::Group, out: &mut Vec<resvg::usvg::Color>) {
            for node in group.children() {
                match node {
                    resvg::usvg::Node::Group(group) => thin_strokes(group, out),
                    resvg::usvg::Node::Path(path) => {
                        if let Some(stroke) = path.stroke()
                            && stroke.width().get() <= 1.0
                            && let resvg::usvg::Paint::Color(color) = stroke.paint()
                        {
                            out.push(*color);
                        }
                    }
                    _ => {}
                }
            }
        }
        for theme in ["auto", "dark", "default", "forest", "neutral", "base"] {
            save_png(&format!("gantt-grid-{theme}"), GANTT, theme);
            let (svg, ..) = svg(GANTT, theme, 0.0).unwrap();
            let tree = crate::mermaid::svg_tree(&svg, String::from(crate::mermaid::FONT_FAMILY), &Default::default()).unwrap();
            let mut lines = Vec::new();
            thin_strokes(tree.root(), &mut lines);
            assert!(lines.len() >= 10, "{theme}: {} grid lines", lines.len());
            for color in lines {
                let light = u32::from(color.red) + u32::from(color.green) + u32::from(color.blue);
                assert!(light >= 3 * 200, "{theme}: a grid line in {color:?}");
            }
        }
    }

    /// One diagram of each kind the app's users write most: drawn, all
    /// their text there (state notes, the ER label without its quotes, bold
    /// requirement titles), no label clipped.
    #[test]
    fn diagrams_of_each_kind() {
        for (name, code, expected) in [
            ("state", STATE, &["Idle", "Running", "Loading", "Ready", "waits for a job", "two sub-states", "start", "loaded"][..]),
            ("class", CLASS, &["Animal", "Dog", "Cat", "Toy", "+makeSound()", "plays with"][..]),
            ("er", ER, &["CUSTOMER", "ORDER", "LINE_ITEM", "PRODUCT", "places", "ordered in", "email"][..]),
            ("requirement", REQUIREMENT, &["fast_render", "renderer", "bench", "<<satisfies>>", "<<verifies>>"][..]),
            ("sequence", SEQUENCE, &["User", "App", "Core", "Open document", "layout happens off the GUI thread", "too large"][..]),
            ("pie", PIE, &["Time spent", "Layout", "Parsing", "Drawing"][..]),
            ("gantt", GANTT, &["Release plan", "Spike", "Integrate", "Settings UI", "Core", "App"][..]),
        ] {
            for theme in ["auto", "dark"] {
                let svg = svg_of(code, theme);
                let found = texts(&svg);
                for text in expected {
                    assert!(found.iter().any(|t| t == text || t.contains(text)), "{name}: no {text:?} in {found:?}");
                }
                assert!(!found.iter().any(|t| t.contains('"')), "{name}: quotes drawn: {found:?}");
                labels_fit(&svg);
                save_png(&format!("{name}-{theme}"), code, theme);
            }
        }
    }

    /// Requirement titles are bold; measured as bold they fit their box
    /// (measured as regular, they were clipped by a letter).
    #[test]
    fn bold_titles_are_measured_bold() {
        let svg = svg_of(REQUIREMENT, "auto");
        let doc = parse(&svg);
        let title = doc
            .descendants()
            .find(|n| n.has_tag_name("text") && n.text() == Some("fast_render") && style(n, "font-weight") == Some("bold"))
            .expect("bold title");
        let viewport: f64 = title.parent().and_then(|v| v.attribute("width")).and_then(|w| w.parse().ok()).expect("width");
        let size: f32 = style(&title, "font-size").and_then(|s| s.trim_end_matches("px").parse().ok()).expect("size");
        assert_eq!(size, 14.0);
        let bold = f64::from(text_width::text_width("fast_render", size, crate::mermaid::FONT_FAMILY, 700));
        let regular = f64::from(text_width::text_width("fast_render", size, crate::mermaid::FONT_FAMILY, 400));
        assert!(bold <= viewport + 0.01 && regular < bold - 2.0, "{regular} / {bold} in {viewport}");
    }

    /// A diagram's text that tries to close an attribute and add markup
    /// stays text: merman escapes it (the vendored renderer did not, which
    /// the SVG check's own tests use). Whatever it gives, nothing injected is
    /// drawn, and quickly.
    #[test]
    fn diagram_text_cannot_add_markup() {
        let red_image = "<image href=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVQI12P4z8AAAAMBAQAY3Y2wAAAAAElFTkSuQmCC\" width=\"99\" height=\"99\"/><rect width=\"99\" height=\"99\" fill=\"#ff0000\"/>";
        for code in [
            with_markup(red_image),
            with_markup("<use href=\"#merman-foreignobject-label-0\"/><use href=\"#merman-foreignobject-label-0\"/>"),
            crate::mermaid::tests::nested_svg_pictures(4, 60),
            crate::mermaid::tests::nested_markers(3, 30),
            format!("flowchart LR\nA[\"{}\"] --> B\nstyle A fill:#fff\"/>{red_image}<rect fill=\"#fff\n", "x"),
            format!("flowchart LR\nA[\"</text>{red_image}<text>\"] --> B\n"),
            format!("classDiagram\nclass A {{\n  +{red_image}\n}}\n"),
        ] {
            let start = crate::cpu_time::Instant::now();
            let result = drawing_by(Renderer::Merman, &code, "default", 0.0);
            let took = start.elapsed();
            if let Ok(d) = &result {
                assert!(d.pictures.is_empty(), "{code}: a picture was added");
                assert!(!d.shapes.iter().any(|s| s.color & 0xffffff == 0xff0000), "{code}: red was drawn");
            }
            assert!(took.as_secs_f64() < 2.0, "{code}: took {took:?}");
        }
    }

    /// With the app's deadline, every slow shape the old renderer's cost
    /// model knew, at 1000 edges, is drawn or is "diagram too large", soon:
    /// Mermaid's edge limit (500) refuses flowcharts while parsing; others
    /// are laid out or refused for their work or the deadline. On a thread
    /// with a 1 MB stack (a GUI thread on Windows) nothing overflows. The
    /// time is the thread's processor time, which a busy machine does not
    /// stretch (the deadline, on the wall clock, only comes sooner).
    #[test]
    fn slow_diagrams_are_refused_or_drawn_in_time() {
        let mut cases: Vec<(String, String)> = SHAPES.iter().map(|&(name, make)| (name.to_owned(), make(1000))).collect();
        // A ring of 300 labeled edges with 100 back edges: refused by a fixed
        // budget of merman's (`MAX_SELECTOR_MATCH_WORK`, not a setting) when it
        // turns the labels into SVG text.
        let mut ring = String::from("flowchart TD\n");
        for i in 0..300 {
            ring += &format!("N{i} -->|edge {i}| N{}\n", (i + 1) % 300);
            if i % 3 == 0 {
                ring += &format!("N{i} -->|back {i}| N{}\n", i / 2);
            }
        }
        cases.push((String::from("labeled ring 300"), ring));
        let mut complete = String::from("flowchart TD\n");
        for i in 0..25 {
            for j in i + 1..25 {
                complete += &format!("K{i} --> K{j}\n");
            }
        }
        cases.push((String::from("complete 25 (300 edges)"), complete));
        cases.push((String::from("messages 500"), messages(500)));
        cases.push((String::from("class 100"), class_dense(100)));
        let results = std::thread::Builder::new()
            .stack_size(1 << 20)
            .spawn(move || {
                TEST_DEADLINE.set(Some(DEADLINE));
                cases
                    .into_iter()
                    .map(|(name, code)| {
                        let start = crate::cpu_time::Instant::now();
                        let result = drawing_by(Renderer::Merman, &code, "auto", 0.0).map(|d| d.shapes.len());
                        (name, result, start.elapsed())
                    })
                    .collect::<Vec<_>>()
            })
            .unwrap()
            .join()
            .unwrap();
        for (name, result, took) in results {
            eprintln!("{name}: {result:?} in {took:?}");
            assert!(result.is_ok() || result.as_ref().err().map(String::as_str) == Some(TOO_LARGE), "{name}: {result:?}");
            // The deadline is 1.5 s; drawing the shapes comes after it.
            let limit = if cfg!(debug_assertions) { 8.0 } else { 4.0 };
            assert!(took.as_secs_f64() < limit, "{name} took {took:?}");
            // Refused for limits that do not depend on time.
            let flowchart = ["diamonds", "bipartite", "complete", "fan", "tree", "ring", "pipeline", "labeled ring 300"];
            if flowchart.contains(&name.as_str()) {
                assert_eq!(result.err().as_deref(), Some(TOO_LARGE), "{name}");
            }
        }
    }

    /// Class, state and ER diagrams past `MAX_RELATIONS` are refused before
    /// the layout: 4600 relations took 5.6 s with the deadline set (merman's
    /// layout of these does not check it all the way through). Smaller ones
    /// draw as before.
    #[test]
    fn many_relations_are_refused_before_the_layout() {
        let make = |kind: &str| SHAPES.iter().find(|shape| shape.0 == kind).expect("shape").1;
        for kind in ["class", "state", "er"] {
            let code = make(kind)(4600);
            assert!(code.len() < 100 * 1024, "{kind}: {}", code.len());
            let start = crate::cpu_time::Instant::now();
            assert_eq!(svg(&code, "auto", 0.0).err().as_deref(), Some(TOO_LARGE), "{kind}");
            let took = start.elapsed();
            assert!(took.as_secs_f64() < 0.5, "{kind} took {took:?}");
            assert!(svg(&make(kind)(300), "auto", 0.0).is_ok(), "{kind}");
        }
    }

    /// A diagram of 300 nodes (some 0.3 s of merman's work), with 1 ms left:
    /// merman stops partway, at once, and that is "too large", through the
    /// whole path too. With time enough, a small one draws.
    #[test]
    fn the_deadline_stops_merman_partway() {
        let mut code = String::from("flowchart TD\n");
        for i in 0..300 {
            code.push_str(&format!("N{i}[Step {i}] -->|go {i}| N{}\n", i + 1));
        }
        let config = || site_config(&look("auto"), false, 14.0);
        // (Processor time: how much work was done, however busy the machine.)
        let start = crate::cpu_time::Instant::now();
        assert!(render(&code, config(), OperationControl::new()).is_ok());
        let whole = start.elapsed();
        let start = crate::cpu_time::Instant::now();
        let stopped = render(&code, config(), OperationControl::new().with_deadline(Duration::from_millis(1)));
        let partway = start.elapsed();
        eprintln!("whole {whole:?}, stopped after {partway:?}");
        assert_eq!(stopped.err().as_deref(), Some(TOO_LARGE));
        // Stopped, not finished and then refused.
        assert!(partway < whole / 2, "{partway:?} of {whole:?}");
        TEST_DEADLINE.set(Some(Duration::from_millis(1)));
        let short = svg(&code, "auto", 0.0).map(|_| ());
        // (By the clock, which a busy machine can let run on for seconds.)
        TEST_DEADLINE.set(Some(20 * DEADLINE));
        let small = svg(TREE, "auto", 0.0).map(|_| ());
        TEST_DEADLINE.set(None);
        assert_eq!(short.err().as_deref(), Some(TOO_LARGE));
        assert!(small.is_ok());
    }

    /// Whatever merman says once the deadline has passed, the diagram is too
    /// large; before it, its errors are its own.
    #[test]
    fn failures_past_the_deadline_are_too_large() {
        let masked = || Err::<(), _>(String::from("invalid semantic model: Requirement divider terminal emission failed"));
        let passed = Some(Instant::now());
        assert_eq!(past_deadline(masked(), passed), Err(String::from(TOO_LARGE)));
        let ahead = Some(Instant::now() + Duration::from_secs(60));
        assert_eq!(past_deadline(masked(), ahead), masked());
        assert_eq!(past_deadline(masked(), None), masked());
        assert_eq!(past_deadline(Ok(()), passed), Ok(()));
    }

    /// Past the deadline nothing more is done, and that is "too large";
    /// Mermaid's edge limit is too, not a syntax error.
    #[test]
    fn limits_read_as_too_large() {
        assert_eq!(control(Some(Instant::now()), &OperationControl::new()).err().as_deref(), Some(TOO_LARGE));
        let edges: String = (0..501).map(|i| format!("N{i} --> N{}\n", i + 1)).collect();
        assert_eq!(svg(&format!("flowchart TD\n{edges}"), "auto", 0.0).err().as_deref(), Some(TOO_LARGE));
        assert!(svg("flowchart TD\n A --> B\n", "auto", 0.0).is_ok());
        // A syntax error is still one.
        let error = svg("sequenceDiagram\n  A ->> : nothing\n  ]]]", "auto", 0.0).err().unwrap_or_default();
        assert!(!error.is_empty() && error != TOO_LARGE, "{error}");
    }

    /// A diagram's own text sizes (`style`, `classDef`, in any unit) stay
    /// within the limits: merman lays a node out at whatever size it is
    /// given (100000 px made a drawing 230 000 units wide), so a diagram with
    /// text larger than titles at the largest setting (twice the text size)
    /// is too large. Those titles still draw.
    #[test]
    fn diagram_text_sizes_are_limited() {
        for code in [
            "flowchart TD\nA[hi] --> B[there]\nstyle B font-size:100000px\n",
            "flowchart TD\nA[hi]:::big --> B[there]\nclassDef big font-size:5000px\n",
            "flowchart TD\nA[hi] --> B[there]\nstyle B font-size:1000em\n",
            "flowchart TD\nA[hi] --> B[there]\nstyle B font-size:300pt\n",
            "classDiagram\nclass A\nstyle A font-size:100000px\n",
            // Past the largest f32: infinite once merman's size is measured.
            "flowchart TD\nA[hi] --> B[there]\nstyle B font-size:1e40px\n",
            "classDiagram\nclass A\nstyle A font-size:1e40px\n",
            "flowchart TD\nA[hi]:::big --> B[there]\nclassDef big font-size:1e300px\n",
        ] {
            let result = drawing_by(Renderer::Merman, code, "auto", 0.0).map(|d| (d.width, d.height));
            assert_eq!(result, Err(String::from(TOO_LARGE)), "{code}");
        }
        // Up to the largest setting, titles included.
        for &(name, code) in KINDS {
            let d = drawing_by(Renderer::Merman, code, "auto", crate::mermaid::MAX_FONT_SIZE).unwrap_or_else(|e| panic!("{name}: {e}"));
            assert!(d.width < 5000.0 && d.height < 5000.0, "{name}: {} x {}", d.width, d.height);
        }
        let own = "flowchart TD\nA[hi] --> B[there]\nstyle B font-size:40px\n";
        assert!(drawing_by(Renderer::Merman, own, "auto", 0.0).is_ok());
    }

    /// The theme setting: "Match app" is transparent in the app's colours,
    /// the named themes are Mermaid's on their own background, and a
    /// diagram that names its theme gets it.
    #[test]
    fn themes() {
        let (auto, _, background) = svg(TREE, "auto", 0.0).unwrap();
        assert_eq!(background, None);
        assert!(auto.contains("#F8FAFC") || auto.to_ascii_lowercase().contains("#f8fafc"));
        assert_eq!(svg(TREE, "dark", 0.0).unwrap().2, Some(0xff33_3333));
        assert_eq!(svg(TREE, "forest", 0.0).unwrap().2, Some(0xffff_ffff));
        let own = format!("%%{{init: {{'theme': 'dark'}}}}%%\n{TREE}");
        let (dark, size, background) = svg(&own, "auto", 0.0).unwrap();
        assert_eq!((size, background), (16.0, Some(0xff33_3333)));
        assert!(!dark.to_ascii_lowercase().contains("#f8fafc"));
        // A diagram cannot change the font, nor the text size past the
        // limits (the size is the app's, see `effective_font_size`).
        let font = format!("%%{{init: {{'fontFamily': 'Comic Sans MS', 'themeVariables': {{'fontFamily': 'Comic Sans MS'}}}}}}%%\n{TREE}");
        assert!(!svg(&font, "auto", 0.0).unwrap().0.contains("Comic"));
        let huge = format!("%%{{init: {{'themeVariables': {{'fontSize': '10000px'}}, 'fontSize': 10000}}}}%%\n{TREE}");
        let (svg_text, size, _) = svg(&huge, "auto", 0.0).unwrap();
        assert_eq!(size, crate::mermaid::MAX_FONT_SIZE);
        assert!(!svg_text.contains("10000px"));
    }

    /// On paper (printing), a diagram that picks the dark theme itself is
    /// drawn in the default one, as the dark setting is; on screen it stays
    /// dark. Other themes it picks stay its own.
    #[test]
    fn a_diagrams_own_dark_theme_prints_light() {
        let default = svg_for(&format!("%%{{init: {{'theme': 'default'}}}}%%\n{TREE}"), "auto", 0.0, true, &OperationControl::new()).unwrap();
        for own in ["%%{init: {'theme': 'dark'}}%%", "%%{init: {'theme': 'Dark'}}%%", "%%{init: {'themeVariables': {'darkMode': true}}}%%"] {
            let code = format!("{own}\n{TREE}");
            let screen = svg_for(&code, "auto", 0.0, false, &OperationControl::new()).unwrap();
            let paper = svg_for(&code, "auto", 0.0, true, &OperationControl::new()).unwrap();
            // On paper, as the default theme; on screen, dark.
            assert_eq!(paper, default, "{own}");
            assert_ne!(screen.0, paper.0, "{own}");
            if !own.contains("darkMode") {
                assert_eq!(screen.2, Some(0xff33_3333), "{own}");
                assert!(screen.0.to_ascii_lowercase().contains("#1f2020"), "{own}");
            }
        }
        let forest = format!("%%{{init: {{'theme': 'forest'}}}}%%\n{TREE}");
        assert_eq!(svg_for(&forest, "auto", 0.0, true, &OperationControl::new()).unwrap().0, svg_for(&forest, "auto", 0.0, false, &OperationControl::new()).unwrap().0);
    }

    /// Formulas (Mermaid's `$$…$$`, in flowchart nodes and edge labels,
    /// alone or in text, and in sequence messages) are drawn by RaTeX as
    /// paths, in the theme's text colour, light or dark. Gives the PNGs to
    /// look at too.
    #[test]
    fn formulas_are_drawn() {
        let cases = [
            ("math-nodes", "flowchart TD\n  A[\"$$x^2$$\"] --> B[\"$$\\frac{a}{b}$$\"]\n", 2),
            ("math-edge", "flowchart LR\n  A[Start] -->|\"$$\\sqrt{2}$$\"| B[End]\n", 1),
            ("math-mixed", "flowchart LR\n  A[\"Area $$\\pi r^2$$ of a circle\"] --> B[Done]\n", 1),
            ("math-sequence", "sequenceDiagram\n  Alice->>Bob: $$\\alpha + \\beta = \\gamma$$\n  Bob-->>Alice: ok\n", 1),
        ];
        for (name, code, formulas) in cases {
            for (theme, ink) in [("auto", "rgba(15,23,42,1)"), ("dark", "rgba(204,204,204,1)")] {
                let (svg, ..) = svg(code, theme, 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
                assert_eq!(svg.matches("merman-prepared-math-native").count(), formulas, "{name} ({theme})");
                assert!(!svg.contains("$$"), "{name} ({theme}): a formula left as text");
                let doc = parse(&svg);
                let paths: Vec<_> = doc
                    .descendants()
                    .filter(|n| n.attribute("id").is_some_and(|id| id.starts_with("merman-prepared-math-")))
                    .flat_map(|formula| formula.descendants().filter(|n| n.has_tag_name("path")))
                    .collect();
                assert!(!paths.is_empty(), "{name} ({theme}): no glyphs");
                // (A sequence message in the dark theme has its own colour.)
                if !name.ends_with("sequence") || theme == "auto" {
                    assert!(paths.iter().all(|p| p.attribute("fill") == Some(ink)), "{name} ({theme})");
                }
                labels_fit(&svg);
                save_png(&format!("{name}-{theme}"), code, theme);
            }
        }
    }

    /// Text beside a formula keeps the spaces between them, as inline text
    /// does: "Area πr² of a circle", not "Areaπr²of a circle". (Mermaid sets
    /// such a line in a flex row, where they are lost, and merman copies
    /// that; core/vendor/merman-render-core puts them back.) Gives the PNGs
    /// to look at too.
    #[test]
    fn text_beside_a_formula_keeps_its_spaces() {
        // With the spaces between its pieces expected (in spaces).
        let cases = [
            ("math-spaces-node", "flowchart LR\n  A[\"Area $$\\pi r^2$$ of a circle\"]\n", &[1.0, 1.0][..]),
            ("math-spaces-edge", "flowchart LR\n  A -->|\"Cost $$x^2$$ each\"| B\n", &[1.0, 1.0]),
            ("math-spaces-two", "flowchart LR\n  A[\"$$a$$ and $$b$$\"]\n", &[1.0, 1.0]),
            ("math-spaces-formulas", "flowchart LR\n  A[\"$$a$$ $$b$$\"]\n", &[1.0]),
            ("math-spaces-formulas-none", "flowchart LR\n  A[\"$$a$$$$b$$\"]\n", &[0.0]),
        ];
        let mut known_space = 0.0;
        for (name, code, spaces) in cases {
            let (svg, ..) = svg(code, "auto", 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
            let doc = parse(&svg);
            let formula = doc
                .descendants()
                .find(|n| n.attribute("id").is_some_and(|id| id.starts_with("merman-prepared-math-")))
                .expect("formula");
            // Its pieces in a row, left to right: text, and formulas (each an
            // svg of its own), with where each starts and ends.
            let mut pieces = Vec::new();
            let mut space = 0.0;
            for node in formula.descendants().filter(|n| n.is_element()) {
                let x: f64 = node.attribute("x").and_then(|x| x.parse().ok()).unwrap_or(0.0);
                if node.has_tag_name("text") {
                    let span = node.descendants().find(|n| n.has_tag_name("tspan")).unwrap_or(node);
                    let size: f32 = style(&span, "font-size").and_then(|s| s.trim_end_matches("!important").trim_end_matches("px").parse().ok()).expect("size");
                    let family = style(&span, "font-family").unwrap_or(crate::mermaid::FONT_FAMILY).replace("!important", "").replace("&quot;", "\"");
                    let content: String = node.descendants().filter(|n| n.is_text()).filter_map(|n| n.text()).collect();
                    space = f64::from(text_width::text_width("a a", size, &family, 400) - text_width::text_width("aa", size, &family, 400));
                    pieces.push((x, x + f64::from(text_width::text_width(&content, size, &family, 400)), content));
                } else if node.has_tag_name("svg") {
                    let width: f64 = node.attribute("width").and_then(|w| w.parse().ok()).expect("width");
                    pieces.push((x, x + width, String::from("$$")));
                }
            }
            pieces.sort_by(|a, b| a.0.total_cmp(&b.0));
            assert_eq!(pieces.len(), spaces.len() + 1, "{name}: {pieces:?}");
            // (Formulas alone: a space as in the labels before, in the same font.)
            if space == 0.0 {
                space = known_space;
            }
            known_space = space;
            assert!(space > 2.0, "{name}: a space of {space}");
            for (pair, spaces) in pieces.windows(2).zip(spaces) {
                let gap = pair[1].0 - pair[0].1;
                assert!(
                    (gap - space * spaces).abs() < 0.5,
                    "{name}: {gap} between {:?} and {:?}, a space is {space}",
                    pair[0].2,
                    pair[1].2
                );
            }
            labels_fit(&svg);
            save_png(name, code, "auto");
        }
    }

    /// An edge label with a formula has the box behind it that a plain edge
    /// label has, in the same colour, so the edge does not run through it.
    /// (merman put the formula in place of the whole label, box and all;
    /// core/vendor/merman-render-core keeps the box.) Gives the PNGs to
    /// look at too.
    #[test]
    fn formulas_in_edge_labels_have_their_box() {
        let cases = [
            ("math-edge-box", "flowchart LR\n  A -->|\"$$x^2$$\"| B\n  C -->|plain| D\n"),
            ("math-edge-box-mixed", "flowchart LR\n  A -->|\"Cost $$x^2$$ each\"| B\n  C -->|plain| D\n"),
        ];
        for (name, code) in cases {
            for theme in ["auto", "dark"] {
                let (svg, ..) = svg(code, theme, 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
                let doc = parse(&svg);
                // Each edge label: the fill of its box (a rect in a colour, not
                // "none"), and whether a formula is drawn after it.
                let mut boxes = Vec::new();
                for label in doc.descendants().filter(|n| n.attribute("class") == Some("edgeLabel")) {
                    let mut fill = None;
                    let mut formula_after = false;
                    for node in label.descendants().filter(|n| n.is_element()) {
                        let referenced = node
                            .attribute("href")
                            .and_then(|href| doc.descendants().find(|d| d.attribute("id") == href.strip_prefix('#')));
                        for drawn in std::iter::once(node).chain(referenced.into_iter().flat_map(|r| r.descendants())) {
                            if drawn.has_tag_name("rect")
                                && let Some(colour) = drawn.attribute("fill").filter(|f| *f != "none")
                            {
                                fill.get_or_insert(colour.to_owned());
                            }
                        }
                        formula_after |= fill.is_some() && node.attribute("class") == Some("merman-prepared-math-native");
                    }
                    let has_formula = label.descendants().any(|n| n.attribute("class") == Some("merman-prepared-math-native"));
                    boxes.push((has_formula, fill, formula_after));
                }
                assert_eq!(boxes.len(), 2, "{name} ({theme}): {boxes:?}");
                let plain = boxes.iter().find(|b| !b.0).and_then(|b| b.1.clone()).expect("a plain label's box");
                let math = boxes.iter().find(|b| b.0).expect("a formula label");
                assert_eq!(math.1.as_deref(), Some(plain.as_str()), "{name} ({theme}): {boxes:?}");
                assert!(math.2, "{name} ({theme}): the formula is not drawn over its box");
                save_png(&format!("{name}-{theme}"), code, theme);
            }
        }
    }

    /// Only edge labels get the box: a formula on a node (an icon or a
    /// picture node too, whose label has the same `labelBkg` markup) is
    /// drawn as merman draws it, with nothing behind it.
    #[test]
    fn formulas_on_nodes_have_no_box() {
        let cases = [
            ("icon", "flowchart LR\n  A@{ icon: \"fa:user\", label: \"$$x^2$$\" }\n"),
            ("image", "flowchart LR\n  B@{ img: \"https://example.org/a.png\", label: \"$$x^2$$\", w: 60, h: 60 }\n"),
            ("plain node", "flowchart LR\n  C[\"$$x^2$$\"]\n"),
        ];
        for (name, code) in cases {
            let (svg, ..) = svg(code, "auto", 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
            assert_eq!(svg.matches("merman-prepared-math-native").count(), 1, "{name}");
            let doc = parse(&svg);
            let node = doc
                .descendants()
                .find(|n| n.attribute("data-et") == Some("node"))
                .expect("node");
            assert!(
                !node.descendants().any(|n| n.attribute("class") == Some("merman-foreignobject-fallback")),
                "{name}: a box behind the formula"
            );
        }
    }

    /// A formula is as large as the label's text: the text size setting,
    /// the diagram's own init line, within the limits; one a `style` makes
    /// larger than any text may be is too large, as such text is.
    #[test]
    fn formulas_follow_the_text_size() {
        let em = |svg: &str| crate::mermaid::largest_formula(svg);
        let code = "flowchart TD\n  A[\"$$x^2$$\"] --> B\n";
        assert_eq!(em(&svg(code, "auto", 0.0).unwrap().0), 14.0);
        assert_eq!(em(&svg(code, "auto", 28.0).unwrap().0), 28.0);
        assert_eq!(em(&svg(code, "auto", 1000.0).unwrap().0), crate::mermaid::MAX_FONT_SIZE);
        let own = format!("%%{{init: {{'themeVariables': {{'fontSize': '40px'}}}}}}%%\n{code}");
        assert_eq!(em(&svg(&own, "auto", 14.0).unwrap().0), 40.0);
        for size in ["300px", "100000px"] {
            let styled = format!("{code}  style A font-size:{size}\n");
            assert_eq!(drawing_by(Renderer::Merman, &styled, "auto", 0.0).err().as_deref(), Some(TOO_LARGE), "{size}");
        }
    }

    /// On paper, a diagram that picks the dark theme draws its formulas in
    /// the default theme's colour too.
    #[test]
    fn formulas_print_light() {
        let code = "%%{init: {'theme': 'dark'}}%%\nflowchart TD\n  A[\"$$x^2$$\"] --> B\n";
        let (paper, ..) = svg_for(code, "auto", 0.0, true, &OperationControl::new()).unwrap();
        let (screen, ..) = svg_for(code, "auto", 0.0, false, &OperationControl::new()).unwrap();
        assert!(screen.contains("rgba(204,204,204,1)") && !paper.contains("rgba(204,204,204,1)"));
        assert!(paper.contains("rgba(51,51,51,1)"));
    }

    /// A formula RaTeX cannot draw (a mistake, or past its own limits) shows
    /// its source as text, and the rest of the diagram is drawn. Formulas
    /// made to be costly end soon on a 1 MB stack (a GUI thread on Windows),
    /// drawn, shown as text, or too large, within the app's deadline.
    #[test]
    fn formulas_that_cannot_be_drawn_are_bounded() {
        let label = |formula: &str| format!("flowchart TD\n  A[\"$${formula}$$\"] --> B[next]\n");
        let typo = svg(&label(r"\frac{a"), "auto", 0.0).unwrap().0;
        assert!(texts(&typo).iter().any(|t| t.contains(r"\frac{a")), "{:?}", texts(&typo));
        assert!(texts(&typo).iter().any(|t| t == "next"));
        // \a is ten x's, \b ten \a's, ... : 10^6 x's from a few hundred bytes.
        let mut bomb = String::from(r"\def\a{xxxxxxxxxx}");
        for level in 1..6u8 {
            let (name, inner) = ((b'a' + level) as char, (b'a' + level - 1) as char);
            bomb.push_str(&format!("\\def\\{name}{{{}}}", format!("\\{inner}").repeat(10)));
        }
        bomb.push_str(r"\f");
        let row = vec!["x"; 100].join("&");
        let cases = vec![
            ("5000 nested fractions", label(&format!("{}x{}", r"\frac{1}{".repeat(5000), "}".repeat(5000)))),
            ("5000 nested braces", label(&format!("{}x{}", "{".repeat(5000), "}".repeat(5000)))),
            ("2000 nested roots", label(&format!("{}x{}", r"\sqrt{".repeat(2000), "}".repeat(2000)))),
            ("3000 nested superscripts", label(&format!("{}y{}", "x^{".repeat(3000), "}".repeat(3000)))),
            ("a 88 KB formula", label(&"a+b+".repeat(22000))),
            ("10^6 x's by macros", label(&bomb)),
            ("a macro calling itself", label(r"\def\a{\a x}\a")),
            ("a 100 by 100 matrix", label(&format!(r"\begin{{matrix}}{}\end{{matrix}}", vec![row; 100].join(r"\\")))),
            (
                "400 formulas",
                format!(
                    "flowchart TD\n{}",
                    (0..400).map(|i| format!("  N{i}[\"$$\\frac{{{i}}}{{2}}$$\"] --> N{}\n", i + 1)).collect::<String>()
                ),
            ),
        ];
        let results = std::thread::Builder::new()
            .stack_size(1 << 20)
            .spawn(move || {
                TEST_DEADLINE.set(Some(DEADLINE));
                cases
                    .into_iter()
                    .map(|(name, code)| {
                        assert!(code.len() < 100 * 1024, "{name}");
                        let start = crate::cpu_time::Instant::now();
                        let result = drawing_by(Renderer::Merman, &code, "auto", 0.0).map(|_| ());
                        (name, result, start.elapsed())
                    })
                    .collect::<Vec<_>>()
            })
            .unwrap()
            .join()
            .unwrap();
        for (name, result, took) in results {
            eprintln!("{name}: {result:?} in {took:?}");
            assert!(result.is_ok() || result.as_ref().err().map(String::as_str) == Some(TOO_LARGE), "{name}: {result:?}");
            let limit = if cfg!(debug_assertions) { 8.0 } else { 4.0 };
            assert!(took.as_secs_f64() < limit, "{name} took {took:?}");
        }
    }

    /// Every kind of diagram, and the largest legitimate ones, stay well
    /// within the limits on the SVG and the shapes; usvg reads the largest
    /// in well under a second of processor time (timed for the 300-node
    /// chart).
    #[test]
    fn merman_diagrams_are_within_the_markup_limits() {
        let mut codes: Vec<(String, String)> = KINDS.iter().map(|&(name, code)| (name.to_owned(), code.to_owned())).collect();
        codes.push((String::from("chain 120"), chain(120, 3)));
        codes.push((String::from("messages 500"), messages(500)));
        codes.push((String::from("class 100"), class_dense(100)));
        codes.push((String::from("gantt 2000"), format!("gantt\ndateFormat YYYY-MM-DD\n{}", "T :t, 2024-01-01, 1d\n".repeat(2000))));
        codes.push((String::from("c4"), String::from("C4Context\n  Person(a, \"Customer\", \"A customer\")\n  System(b, \"Bank\", \"The bank\")\n  Rel(a, b, \"Uses\")\n")));
        let mut pipeline = String::from("flowchart TD\n");
        for i in 0..300 {
            if i % 10 == 9 {
                pipeline.push_str(&format!("N{i}{{Check {i}?}} -->|yes| N{}[Step {}]\nN{i} -->|no| E{i}([Failed {i}])\n", i + 1, i + 1));
            } else {
                pipeline.push_str(&format!("N{i}[Step {i}] --> N{}\n", i + 1));
            }
        }
        codes.push((String::from("300 nodes"), pipeline));
        for (name, code) in &codes {
            let start = std::time::Instant::now();
            let (svg, ..) = svg(code, "auto", 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
            let made = start.elapsed();
            let xml = parse(&svg);
            let elements = xml.descendants().filter(|n| n.is_element()).count();
            let depth = xml.descendants().map(|n| n.ancestors().count()).max().unwrap_or(0);
            let start = crate::cpu_time::Instant::now();
            let tree = crate::mermaid::svg_tree(&svg, String::from(crate::mermaid::FONT_FAMILY), &Default::default()).unwrap_or_else(|e| panic!("{name}: {e}"));
            let read = start.elapsed();
            drop(tree);
            let d = drawing_by(Renderer::Merman, code, "auto", 0.0).unwrap_or_else(|e| panic!("{name}: {e}"));
            eprintln!(
                "{name}: {} KB, {elements} elements, depth {depth}, {} shapes; merman {made:?}, check + usvg {read:?}",
                svg.len() / 1024,
                d.shapes.len()
            );
            assert!(elements * 4 < 200_000 && depth * 2 < 64 && d.shapes.len() * 10 < 200_000, "{name}");
            assert!(read.as_secs_f64() < if cfg!(debug_assertions) { 3.0 } else { 1.0 }, "{name}: usvg took {read:?}");
        }
    }
}
