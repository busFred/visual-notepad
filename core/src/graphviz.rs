//! Graphviz DOT diagrams: layout-rs parses the DOT text and lays the graph
//! out, it is drawn here as SVG in the look of Mermaid's modern theme (its
//! font and colours), and mermaid.rs turns that SVG into shapes for Qt
//! exactly as it does a Mermaid diagram's, with the same checks and limits.
//!
//! Of layout-rs only the parser, the layout and the shapes' geometry are
//! used. Its graph builder is replaced (`Builder`): it would copy every
//! attribute of a scope onto each edge, it measures text as wide as it is
//! tall, and it hands the layout edges in an order that makes it search
//! every path of the graph for each edge (exponential: 30 diamonds in a row
//! never finish). Its SVG writer is replaced too (`Canvas`, through its
//! `RenderBackend` trait): it hard-codes Times and black, and writes text
//! along paths, clip paths and attribute text from the graph unchecked.

use std::collections::HashMap;
use std::fmt::Write as _;
use std::rc::Rc;

use layout::core::base::Orientation;
use layout::core::color::Color;
use layout::core::format::{ClipHandle, RenderBackend};
use layout::core::geometry::Point;
use layout::core::style::{LineStyleKind, StyleAttr};
use layout::gv::DotParser;
use layout::gv::parser::ast;
use layout::gv::record::record_builder;
use layout::std_shapes::render::get_shape_size;
use layout::std_shapes::shapes::{Arrow, Element, LineEndKind, ShapeKind};
use layout::topo::layout::VisualGraph;

use crate::{ffi, mermaid, text_width};

/// The look of a diagram: Mermaid's "modern" theme as mermaid-rs-renderer
/// 0.3 has it, in the bundled font.
struct Theme {
    font_family: &'static str,
    font_size: f32,
    primary_color: &'static str,
    secondary_color: &'static str,
    primary_text_color: &'static str,
    primary_border_color: &'static str,
    line_color: &'static str,
}

const MODERN: Theme = Theme {
    font_family: mermaid::FONT_FAMILY,
    font_size: 14.0,
    primary_color: "#F8FAFC",
    secondary_color: "#E2E8F0",
    primary_text_color: "#0F172A",
    primary_border_color: "#94A3B8",
    line_color: "#64748B",
};

/// Longest diagram source (bytes) that is laid out, as for Mermaid.
const MAX_SOURCE_BYTES: usize = 100 * 1024;
/// Deepest nesting of braces (subgraphs, and records' fields in labels).
/// The parser and the record reader recurse at each level; past a few
/// thousand they would overflow the stack, which no catch_unwind survives.
/// Real graphs nest a few levels.
const MAX_NESTING: usize = 64;

/// Limits on the layout, which layout-rs cannot be told to stop once it has
/// begun: the graph is measured before it starts.
///
/// Nearly all the time goes to its search for fewer crossings, which swaps
/// neighbours in each rank until no swap helps, 50 times over: measured here
/// (release build, one thread, CPU time) a tree of 300 nodes took 0.66 s and
/// of 400 1.2 s, a complete graph of 17 nodes (136 edges) 1.3 s, a ring of 46
/// nodes with 90 back and cross edges 2.2 s, a random graph of 1000 nodes and
/// edges 0.9 s; a chain of 2000 nodes 0.06 s, a fan of 1000 0.13 s, 4000
/// edges between two ranks of 64 0.23 s. `layout_cost` estimates that work
/// (`MAX_CROSSING_WORK`; those took 0.07 to 0.22 ms per thousand, rings the
/// most) once the graph is in ranks, which it works out as layout-rs would,
/// without layout-rs. layout-rs's own ranking (`MAX_RANK_WORK`) is quick for
/// all of the above (20 ms at most, a chain of 1,900 labelled edges), but
/// not for every graph: see `layout_cost`. Everything else is about linear
/// in the points laid out (`MAX_POINTS`: nodes, labels and a point for each
/// rank an edge crosses).
const MAX_CROSSING_WORK: f64 = 6_000_000.0;
const MAX_POINTS: usize = 5000;
/// About 0.1 s of layout-rs's ranking: measured 0.7 to 0.8 ns a step
/// (release build), 3.1 s for 3.9 billion.
const MAX_RANK_WORK: f64 = 100_000_000.0;
/// Most points in one rank. layout-rs's placer takes about the cube of a
/// rank's width: measured (release build) 2,000 nodes side by side 0.96 s,
/// one node with 1,000, 2,000 and 4,000 edges to itself 0.12, 0.75 and
/// 5.5 s (each such edge is a point in its node's rank). The widest the
/// node limit alone allows, 2,000 nodes, is the most let through; 1,000
/// nodes each with an edge to itself, as wide, took a quarter longer (3.2 s
/// against 2.5 s on a busy machine).
const MAX_RANK_WIDTH: usize = 2000;
/// Most nodes and edges read, and most characters of labels drawn (each
/// laid out by usvg; the outlines are limited again in mermaid.rs).
const MAX_NODES: usize = 2000;
const MAX_EDGES: usize = 4000;
const MAX_LABEL_CHARS: usize = 50_000;

/// The widest line a diagram may draw with. (Text sizes, the setting's and a
/// node's or edge's own `fontsize`, are kept within Mermaid's bounds.)
const MAX_PEN_WIDTH: usize = 8;

/// Line height of labels, in font sizes.
const LINE_HEIGHT: f64 = 1.2;
/// Room around a label in a box, and the smallest ellipse (Graphviz's
/// default, 0.75 by 0.5 inch, at 72 pixels an inch).
const BOX_PADDING: (f64, f64) = (12.0, 8.0);
const MIN_ELLIPSE: (f64, f64) = (54.0, 36.0);
/// Rounding of a node drawn `style=rounded`, as Mermaid rounds its boxes.
const ROUNDED_RADIUS: usize = 6;
/// Arrowheads, as Mermaid draws them: 8 long, 8 wide.
const ARROW_LENGTH: f64 = 8.0;
const ARROW_HALF_WIDTH: f64 = 4.0;
/// Room around the drawing.
const MARGIN: f64 = 8.0;

fn too_large() -> String {
    String::from("diagram too large")
}

/// The diagram as shapes for Qt (see `ffi::DiagramDrawing`), its text
/// `font_size` pixels high at 100 % (0: the theme's); an error for DOT
/// layout-rs cannot read, or "diagram too large".
#[cfg(test)]
pub fn drawing(code: &str, font_size: f32) -> Result<ffi::DiagramDrawing, String> {
    drawing_for(code, font_size, &mermaid::RenderCancel::new())
}

/// `drawing`, called off by `cancel` (then "cancelled"): not started if it
/// already is, else stopped after the layout (which cannot be interrupted)
/// at the next check, as Mermaid's renders are.
pub fn drawing_for(code: &str, font_size: f32, cancel: &mermaid::RenderCancel) -> Result<ffi::DiagramDrawing, String> {
    text_width::with_scan_budget(|| draw_with_budget(code, font_size, cancel))
}

fn draw_with_budget(code: &str, font_size: f32, cancel: &mermaid::RenderCancel) -> Result<ffi::DiagramDrawing, String> {
    let mut stop = mermaid::Stop::new(None, cancel);
    stop.check()?;
    let theme = &MODERN;
    mermaid::fonts();
    let drawing = (|| {
        let svg = svg_with_stop(code, font_size, theme, &mut stop)?;
        let mut drawing = mermaid::tree_drawing(&mermaid::svg_tree(&svg, theme.font_family.to_owned(), &stop)?, &stop)?;
        // The size of most of its text (a node's own `fontsize` aside), for the
        // app's least text size of wide diagrams.
        drawing.font_size = text_size_of(font_size, theme) as f32;
        Ok(drawing)
    })();
    // Refused past its deadline, maybe only for how busy the machine was:
    // the app tries it once more, as it does a Mermaid diagram.
    stop.tell_out_of_time(&drawing, cancel);
    drawing
}

/// The text size of nodes and edges that set none (see `svg`).
fn text_size_of(font_size: f32, theme: &Theme) -> usize {
    mermaid::effective_font_size(font_size, None, theme.font_size).round() as usize
}

/// The diagram's SVG; the limits on the source and the graph apply.
#[cfg(test)]
fn svg(code: &str, font_size: f32, theme: &Theme) -> Result<String, String> {
    svg_with_stop(code, font_size, theme, &mut mermaid::Stop::default())
}

fn svg_with_stop(code: &str, font_size: f32, theme: &Theme, stop: &mut mermaid::Stop) -> Result<String, String> {
    if code.len() > MAX_SOURCE_BYTES || nesting(code) > MAX_NESTING {
        return Err(too_large());
    }
    // The user's size as for Mermaid (DOT has no init line; a graph's own
    // `fontsize` is that of its label, which layout-rs does not draw).
    let font_size = text_size_of(font_size, theme);
    // layout-rs asserts what it expects and indexes without checking; a
    // graph it cannot take is an error like any other (the bridge would
    // catch the panic too, but say less).
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let graph = DotParser::new(&line_ends(code)).process().map_err(syntax_error)?;
        let mut builder = Builder::new();
        builder.graph(&graph)?;
        // (Builds nodes' shapes and counts their labels' text.)
        // (As long as a Mermaid diagram may take; the crate's tests have no
        // limit unless they set one.)
        stop.deadline = crate::merman_svg::time_allowed().map(|allowed| std::time::Instant::now() + allowed);
        let mut visual = builder.visual_graph(theme, font_size, stop)?;
        stop.check()?;
        // do_it combines uninterruptible layout with callbacks to Canvas.
        // Resume the clock at the first text callback, or after do_it.
        let remaining = stop.deadline.take().map(|deadline| deadline.saturating_duration_since(std::time::Instant::now()));
        if !layout_cost(&builder).affordable() {
            return Err(too_large());
        }
        let mut canvas = Canvas::new(theme, builder.mirrored(), stop.clone(), remaining);
        // (layout-rs asserts a graph has nodes; one without draws nothing,
        // as a Mermaid diagram with nothing but its header does.)
        if !builder.nodes.is_empty() {
            visual.do_it(false, false, false, &mut canvas);
        }
        canvas.resume();
        *stop = canvas.stop.clone();
        stop.check()?;
        Ok(canvas.finish())
    }))
    .unwrap_or_else(|_| Err(String::from(LAYOUT_FAILED)))
}

/// `code` with each `\r` in a quoted string written `\n`. Graphviz ends a
/// line of a label at `\n`, `\l` and `\r` (centred, left and right); the
/// parser turns the first two into line ends but `\r` into an `r`. (Lines
/// are all centred here.) Comments (`//`, `/* */`, and a `#` first on its
/// line) are left as they are: a quote in one starts no string.
fn line_ends(code: &str) -> std::borrow::Cow<'_, str> {
    if !code.contains("\\r") {
        return code.into();
    }
    let mut out = String::with_capacity(code.len());
    let (mut quoted, mut line_start) = (false, true);
    let mut chars = code.chars().peekable();
    while let Some(c) = chars.next() {
        out.push(c);
        let at_start = std::mem::replace(&mut line_start, c == '\n');
        match c {
            '"' => quoted = !quoted,
            '\\' if quoted => match chars.next() {
                Some('r') => out.push('n'),
                Some(next) => out.push(next),
                None => {}
            },
            // To the end of the line (as the parser ends one, at any control
            // character).
            '#' if !quoted && at_start => {
                while let Some(next) = chars.next_if(|next| !next.is_ascii_control()) {
                    out.push(next);
                }
            }
            '/' if !quoted => match chars.peek() {
                Some('/') => {
                    while let Some(next) = chars.next_if(|next| !next.is_ascii_control()) {
                        out.push(next);
                    }
                }
                Some('*') => {
                    // (`/*/` is not closed.)
                    out.extend(chars.next());
                    let mut before = ' ';
                    for next in chars.by_ref() {
                        out.push(next);
                        if before == '*' && next == '/' {
                            break;
                        }
                        before = next;
                    }
                }
                _ => {}
            },
            _ => {}
        }
    }
    out.into()
}

/// The parser's error as shown under the source. (It says nothing of where;
/// "port" is what it says when a node's name is missing.)
fn syntax_error(error: String) -> String {
    let error = if error == "port" { String::from("Expected a node name") } else { error };
    format!("DOT syntax error: {}", error.trim_end_matches('.').trim())
}

/// What a graph that made layout-rs panic shows.
const LAYOUT_FAILED: &str = "this graph could not be laid out";

/// The deepest nesting of braces anywhere in `code`, labels included (a
/// record's fields nest in its label), counting an unclosed one to the end.
fn nesting(code: &str) -> usize {
    let (mut depth, mut deepest) = (0usize, 0usize);
    for c in code.chars() {
        match c {
            '{' => {
                depth += 1;
                deepest = deepest.max(depth);
            }
            '}' => depth = depth.saturating_sub(1),
            _ => {}
        }
    }
    deepest
}

/// The attributes drawing uses; others are left out (as layout-rs ignores
/// them), so an edge carries a handful at most.
const USED_ATTRIBUTES: &[&str] = &["label", "shape", "style", "color", "fillcolor", "fontsize", "penwidth", "rankdir"];

/// Attributes by name; values shared, not copied, by every node and edge
/// they apply to.
type Attributes = HashMap<&'static str, Rc<str>>;

/// A stack of scopes of default attributes, as layout-rs keeps them: a
/// `node [...]` statement adds to the innermost, a subgraph opens one.
#[derive(Default)]
struct Scopes(Vec<Attributes>);

impl Scopes {
    fn insert(&mut self, list: &ast::AttributeList) {
        if let Some(scope) = self.0.last_mut() {
            add(scope, list);
        }
    }

    /// All of them, the innermost first.
    fn flatten(&self) -> Attributes {
        let mut all = Attributes::new();
        for scope in &self.0 {
            all.extend(scope.iter().map(|(&k, v)| (k, v.clone())));
        }
        all
    }
}

fn add(attributes: &mut Attributes, list: &ast::AttributeList) {
    for (name, value) in list.iter() {
        if let Some(&name) = USED_ATTRIBUTES.iter().find(|&&used| used == name) {
            attributes.insert(name, Rc::from(value.as_str()));
        }
    }
}

struct EdgeDesc {
    from: usize,
    to: usize,
    attributes: Attributes,
    directed: bool,
    from_port: Option<String>,
    to_port: Option<String>,
}

/// Turns the parsed graph into nodes and edges with their attributes, as
/// layout-rs's GraphBuilder does (a node takes the defaults in force where
/// it is first named; naming it in a node statement again adds them), within
/// the limits on their number and their labels.
struct Builder {
    graph: Scopes,
    node: Scopes,
    edge: Scopes,
    /// The outermost graph's attributes (`rankdir`).
    root: Attributes,
    index: HashMap<String, usize>,
    nodes: Vec<(String, Attributes)>,
    edges: Vec<EdgeDesc>,
}

impl Builder {
    fn new() -> Self {
        Builder {
            graph: Scopes::default(),
            node: Scopes::default(),
            edge: Scopes::default(),
            root: Attributes::new(),
            index: HashMap::new(),
            nodes: Vec::new(),
            edges: Vec::new(),
        }
    }

    fn graph(&mut self, graph: &ast::Graph) -> Result<(), String> {
        self.graph.0.push(Attributes::new());
        self.node.0.push(Attributes::new());
        self.edge.0.push(Attributes::new());
        for statement in &graph.list.list {
            match statement {
                ast::Stmt::Edge(edge) => self.edge_statement(edge)?,
                ast::Stmt::Node(node) => {
                    let index = self.node_named(&node.id.name)?;
                    let attributes = &mut self.nodes[index].1;
                    attributes.extend(self.node.flatten());
                    add(attributes, &node.list);
                }
                ast::Stmt::Attribute(statement) => match statement.target {
                    ast::AttrStmtTarget::Graph => self.graph.insert(&statement.list),
                    ast::AttrStmtTarget::Node => self.node.insert(&statement.list),
                    ast::AttrStmtTarget::Edge => self.edge.insert(&statement.list),
                },
                ast::Stmt::SubGraph(subgraph) => self.graph(subgraph)?,
            }
        }
        if self.graph.0.len() == 1 {
            self.root = self.graph.flatten();
        }
        self.graph.0.pop();
        self.node.0.pop();
        self.edge.0.pop();
        Ok(())
    }

    fn edge_statement(&mut self, edge: &ast::EdgeStmt) -> Result<(), String> {
        let mut attributes = self.edge.flatten();
        add(&mut attributes, &edge.list);
        let mut from = (self.node_named(&edge.from.name)?, &edge.from.port);
        for (id, kind) in &edge.to {
            let to = (self.node_named(&id.name)?, &id.port);
            if self.edges.len() >= MAX_EDGES {
                return Err(too_large());
            }
            self.edges.push(EdgeDesc {
                from: from.0,
                to: to.0,
                attributes: attributes.clone(),
                directed: matches!(kind, ast::ArrowKind::Arrow),
                from_port: from.1.clone(),
                to_port: to.1.clone(),
            });
            from = to;
        }
        Ok(())
    }

    /// The node called `name`, made with the defaults in force if new.
    fn node_named(&mut self, name: &str) -> Result<usize, String> {
        if let Some(&index) = self.index.get(name) {
            return Ok(index);
        }
        if self.nodes.len() >= MAX_NODES {
            return Err(too_large());
        }
        self.index.insert(name.to_owned(), self.nodes.len());
        self.nodes.push((name.to_owned(), self.node.flatten()));
        Ok(self.nodes.len() - 1)
    }

    /// Whether the drawing is mirrored across (`rankdir=RL`) and up and down
    /// (`BT`): layout-rs lays out only left to right and top to bottom.
    fn mirrored(&self) -> (bool, bool) {
        let dir = self.root.get("rankdir").map(|v| v.trim().to_ascii_uppercase());
        (dir.as_deref() == Some("RL"), dir.as_deref() == Some("BT"))
    }

    /// The graph for layout-rs: nodes in the look of `theme`, text
    /// `font_size` pixels high unless a node or edge asks otherwise.
    fn visual_graph(&self, theme: &Theme, font_size: usize, stop: &mermaid::Stop) -> Result<VisualGraph, String> {
        let orientation = match self.root.get("rankdir").map(|v| v.trim().to_ascii_uppercase()) {
            Some(dir) if dir == "LR" || dir == "RL" => Orientation::LeftToRight,
            _ => Orientation::TopToBottom,
        };
        let mut label_chars = 0usize;
        let mut count = |label: &str| {
            label_chars += label.chars().count();
            if label_chars > MAX_LABEL_CHARS { Err(too_large()) } else { Ok(()) }
        };
        let mut visual = VisualGraph::new(orientation);
        // (Checking that the graph has no cycles after each edge searches
        // all of its paths.)
        visual.dag.set_validate(false);
        let mut handles = Vec::with_capacity(self.nodes.len());
        for (name, attributes) in &self.nodes {
            let label = attributes.get("label").map_or(name.as_str(), |l| l);
            count(label)?;
            handles.push(visual.add_node(node_element(label, attributes, orientation, theme, font_size, stop)?));
        }
        for edge in self.ordered_edges() {
            let label = edge.attributes.get("label").map_or("", |l| l);
            count(label)?;
            let mut arrow = edge_arrow(label, &edge, theme, font_size);
            let (mut from, mut to) = (edge.from, edge.to);
            if edge.reversed {
                std::mem::swap(&mut from, &mut to);
                arrow = arrow.reverse();
            }
            visual.add_edge(arrow, handles[from], handles[to]);
        }
        Ok(visual)
    }

    /// The edges in an order layout-rs can take cheaply. As it adds an edge
    /// it reverses it if it closes a cycle, which it finds by searching all
    /// paths onward from the edge's end. So edges that close cycles (by a
    /// depth-first search) are reversed here, as it would, and the edges
    /// are handed over in topological order of where they start: then
    /// nothing leaves an edge's end yet when it is added, and the search
    /// stops at once.
    fn ordered_edges(&self) -> Vec<OrderedEdge<'_>> {
        let n = self.nodes.len();
        let mut out: Vec<Vec<usize>> = vec![Vec::new(); n];
        for (i, edge) in self.edges.iter().enumerate() {
            out[edge.from].push(i);
        }
        // Iterative depth-first search (a deep graph would overflow the
        // stack): 0 unseen, 1 on the path, 2 done.
        let mut state = vec![0u8; n];
        let mut finished = Vec::with_capacity(n);
        let mut reversed = vec![false; self.edges.len()];
        for root in 0..n {
            if state[root] != 0 {
                continue;
            }
            state[root] = 1;
            let mut stack = vec![(root, 0usize)];
            while let Some((node, next)) = stack.last_mut() {
                if let Some(&i) = out[*node].get(*next) {
                    *next += 1;
                    let to = self.edges[i].to;
                    match state[to] {
                        0 => {
                            state[to] = 1;
                            stack.push((to, 0));
                        }
                        1 => reversed[i] = to != self.edges[i].from,
                        _ => {}
                    }
                } else {
                    state[*node] = 2;
                    finished.push(*node);
                    stack.pop();
                }
            }
        }
        // Every edge, reversed or not, now goes from a node finished later
        // to one finished earlier.
        let mut rank = vec![0usize; n];
        for (position, &node) in finished.iter().rev().enumerate() {
            rank[node] = position;
        }
        let mut edges: Vec<OrderedEdge> = self
            .edges
            .iter()
            .enumerate()
            .map(|(i, edge)| OrderedEdge { edge, reversed: reversed[i] })
            .collect();
        edges.sort_by_key(|e| rank[e.ends().0]);
        edges
    }
}

/// What laying a graph out will take (see `MAX_CROSSING_WORK`).
struct LayoutCost {
    /// Nodes, edge labels and points where edges cross ranks.
    points: usize,
    /// About how many steps the search for fewer crossings takes.
    crossing_work: f64,
    /// About how many steps putting the nodes in ranks takes (see
    /// `MAX_RANK_WORK`), counted until it passes that.
    rank_work: f64,
    /// Points in the widest rank, with a point for each edge to its own
    /// start (see `MAX_RANK_WIDTH`).
    widest_rank: usize,
    /// How many nodes each rank has once ranked (to check against layout-rs).
    #[cfg(test)]
    nodes_in_ranks: Vec<usize>,
}

/// Measures the graph `builder` hands layout-rs by doing the first part of
/// its layout here, as it does it but quickly: putting the nodes in ranks
/// (each as far down as its longest path from the top), then sinking each
/// node with more edges below than above to just over its nearest node
/// below, over the nodes in order, again until none moves.
///
/// layout-rs finds a node's rank by searching the ranks from the top, so a
/// node that must sink far sinks only after the nodes below it have, one
/// per pass: a chain of a thousand nodes joining another at its end took
/// 2.7 s (release build) in 1,000 passes. Its work is counted here (the
/// nodes it searches past, and each node each pass) rather than done.
///
/// The search for fewer crossings goes over each rank, comparing each node
/// with the next by the edges they have to the ranks around (finding each
/// end in those ranks' lists), again until no swap helps: about as many
/// times as the widest rank has nodes, or as there are ranks with more than
/// one, whichever is more. An edge that crosses ranks gets a point on each,
/// with an edge to it and from it. An edge to its own start gets a point in
/// its node's rank only after that search.
fn layout_cost(builder: &Builder) -> LayoutCost {
    // The graph as layout-rs ranks it: an edge with a label goes through a
    // node of its own (added after the others), an edge to its own start is
    // not ranked.
    let mut successors: Vec<Vec<usize>> = vec![Vec::new(); builder.nodes.len()];
    let mut loops = vec![0usize; builder.nodes.len()];
    for edge in builder.ordered_edges() {
        let (from, to) = edge.ends();
        if from == to {
            loops[from] += 1;
            continue;
        }
        if edge.attributes.get("label").is_some_and(|l| !l.is_empty()) {
            successors.push(vec![to]);
            let label = successors.len() - 1;
            successors[from].push(label);
        } else {
            successors[from].push(to);
        }
    }
    let n = successors.len();
    if n == 0 {
        return LayoutCost {
            points: 0,
            crossing_work: 0.0,
            rank_work: 0.0,
            widest_rank: 0,
            #[cfg(test)]
            nodes_in_ranks: Vec::new(),
        };
    }
    let mut predecessors = vec![0usize; n];
    for &to in successors.iter().flatten() {
        predecessors[to] += 1;
    }
    // Longest paths from the top, in topological order (the edges go one
    // way: see `ordered_edges`).
    let mut level = vec![0usize; n];
    let mut waiting = predecessors.clone();
    let mut ready: Vec<usize> = (0..n).filter(|&v| waiting[v] == 0).collect();
    while let Some(v) = ready.pop() {
        for &to in &successors[v] {
            level[to] = level[to].max(level[v] + 1);
            waiting[to] -= 1;
            if waiting[to] == 0 {
                ready.push(to);
            }
        }
    }
    let ranks = level.iter().max().map_or(0, |&l| l + 1);
    // Nodes in each rank, summed from the top as a Fenwick tree: the nodes
    // layout-rs searches past to find a node in rank r.
    let mut tree = vec![0f64; ranks + 1];
    let add = |tree: &mut Vec<f64>, r: usize, d: f64| {
        let mut i = r + 1;
        while i < tree.len() {
            tree[i] += d;
            i += i & i.wrapping_neg();
        }
    };
    let above = |tree: &Vec<f64>, r: usize| {
        let (mut i, mut sum) = (r + 1, 0.0);
        while i > 0 {
            sum += tree[i];
            i -= i & i.wrapping_neg();
        }
        sum
    };
    for &l in &level {
        add(&mut tree, l, 1.0);
    }
    let mut rank_work = 0.0;
    loop {
        let mut moved = false;
        rank_work += n as f64;
        for v in 0..n {
            let (backs, fwds) = (predecessors[v], successors[v].len());
            if backs > fwds || backs + fwds == 0 {
                continue;
            }
            rank_work += above(&tree, level[v]);
            let mut nearest = n;
            for &to in &successors[v] {
                rank_work += above(&tree, level[to]);
                nearest = nearest.min(level[to]);
            }
            if nearest > level[v] + 1 {
                // (Found again to be moved.)
                rank_work += above(&tree, level[v]);
                add(&mut tree, level[v], -1.0);
                level[v] = nearest - 1;
                add(&mut tree, level[v], 1.0);
                moved = true;
            }
        }
        if !moved || rank_work > MAX_RANK_WORK {
            break;
        }
    }
    let mut width = vec![0f64; ranks];
    for &l in &level {
        width[l] += 1.0;
    }
    // Edge ends in each rank.
    let mut degree = vec![0f64; ranks];
    for (v, out) in successors.iter().enumerate() {
        let from = level[v];
        for &to in out {
            let to = level[to];
            for r in from + 1..to {
                width[r] += 1.0;
                degree[r] += 2.0;
            }
            degree[from] += 1.0;
            degree[to] += 1.0;
        }
    }
    let w = |r: usize| width.get(r).copied().unwrap_or(0.0);
    let crowded = width.iter().filter(|&&w| w >= 2.0).count() as f64;
    let passes = width.iter().copied().fold(crowded, f64::max);
    // Per rank and pass: each node but the last, by its edges, against the
    // ranks around.
    let per_pass: f64 = (0..ranks)
        .map(|r| degree[r] * (width[r] - 1.0) / width[r].max(1.0) * (w(r + 1) + if r > 0 { w(r - 1) } else { 0.0 }))
        .sum();
    for (v, &count) in loops.iter().enumerate() {
        width[level[v]] += count as f64;
    }
    LayoutCost {
        points: width.iter().sum::<f64>() as usize,
        crossing_work: passes * per_pass,
        rank_work,
        widest_rank: width.iter().copied().fold(0.0, f64::max) as usize,
        #[cfg(test)]
        nodes_in_ranks: {
            let mut count = vec![0usize; ranks];
            for &l in &level {
                count[l] += 1;
            }
            count
        },
    }
}

impl LayoutCost {
    fn affordable(&self) -> bool {
        self.points <= MAX_POINTS
            && self.crossing_work <= MAX_CROSSING_WORK
            && self.rank_work <= MAX_RANK_WORK
            && self.widest_rank <= MAX_RANK_WIDTH
    }
}

struct OrderedEdge<'a> {
    edge: &'a EdgeDesc,
    reversed: bool,
}

impl OrderedEdge<'_> {
    /// Where it starts and ends as laid out.
    fn ends(&self) -> (usize, usize) {
        if self.reversed { (self.edge.to, self.edge.from) } else { (self.edge.from, self.edge.to) }
    }
}

impl std::ops::Deref for OrderedEdge<'_> {
    type Target = EdgeDesc;
    fn deref(&self) -> &EdgeDesc {
        self.edge
    }
}

/// A colour named or written (#rrggbb, #rrggbbaa) as Graphviz takes it (the
/// first of a list), or `None` for one layout-rs does not know.
fn color(value: Option<&Rc<str>>) -> Option<Color> {
    let value = value?.split(':').next()?.trim().to_ascii_lowercase();
    match value.as_str() {
        "none" | "transparent" | "invis" => Some(Color::transparent()),
        _ => Color::from_name(&value),
    }
}

fn theme_color(hex: &str) -> Color {
    Color::from_name(&hex.to_ascii_lowercase()).unwrap_or_else(Color::transparent)
}

fn font_size_of(attributes: &Attributes, default: usize) -> usize {
    attributes
        .get("fontsize")
        .and_then(|v| v.trim().parse::<f32>().ok())
        .filter(|v| v.is_finite())
        .map_or(default, |v| v.clamp(mermaid::MIN_FONT_SIZE, mermaid::MAX_FONT_SIZE).round() as usize)
}

fn pen_width_of(attributes: &Attributes) -> usize {
    attributes
        .get("penwidth")
        .and_then(|v| v.trim().parse::<f32>().ok())
        .filter(|v| v.is_finite())
        .map_or(1, |v| (v.round().max(0.0) as usize).min(MAX_PEN_WIDTH))
}

fn has_style(attributes: &Attributes, style: &str) -> bool {
    attributes.get("style").is_some_and(|v| v.split(',').any(|s| s.trim() == style))
}

/// How wide and tall `label` is drawn: measured in the bundled font, as it is
/// drawn, and a character it lacks in the font it is drawn in instead (see
/// text_width.rs). layout-rs's own guess (a font size for every character)
/// makes nodes twice too wide.
fn text_size(label: &str, font_size: usize, stop: &mermaid::Stop) -> Result<(f64, f64), String> {
    let size = font_size as f64;
    let mut lines = 0usize;
    let mut widest = 0f64;
    for line in label.split('\n') {
        stop.check()?;
        lines += 1;
        let width = f64::from(text_width::text_width(line, size as f32, mermaid::BUNDLED_FAMILY, 400));
        widest = widest.max(width);
    }
    Ok((widest, lines as f64 * size * LINE_HEIGHT))
}

fn node_element(
    label: &str,
    attributes: &Attributes,
    orientation: Orientation,
    theme: &Theme,
    default_font_size: usize,
    stop: &mermaid::Stop,
) -> Result<Element, String> {
    let font_size = font_size_of(attributes, default_font_size);
    let shape_name = attributes.get("shape").map_or(String::new(), |s| s.trim().to_ascii_lowercase());
    let mut line = color(attributes.get("color")).unwrap_or_else(|| theme_color(&theme.primary_border_color));
    let default_fill = if has_style(attributes, "filled") { &theme.secondary_color } else { &theme.primary_color };
    let mut fill = color(attributes.get("fillcolor")).unwrap_or_else(|| theme_color(default_fill));
    let mut rounded = if has_style(attributes, "rounded") { ROUNDED_RADIUS } else { 0 };
    let line_width = pen_width_of(attributes);
    // Records lay their fields out across the graph's direction, as in
    // layout-rs (which flips every node's).
    let orientation = orientation.flip();
    let (text_width, text_height) = text_size(label, font_size, stop)?;
    let boxed = (text_width + 2.0 * BOX_PADDING.0, text_height + 2.0 * BOX_PADDING.1);
    let ellipse = (
        (text_width * std::f64::consts::SQRT_2 + BOX_PADDING.0).max(MIN_ELLIPSE.0),
        (text_height * std::f64::consts::SQRT_2 + BOX_PADDING.1).max(MIN_ELLIPSE.1),
    );
    let round = |(w, h): (f64, f64)| (w.max(h), w.max(h));
    let (shape, size) = match shape_name.as_str() {
        "box" | "rect" | "rectangle" | "square" => {
            let size = if shape_name == "square" { round(boxed) } else { boxed };
            (ShapeKind::Box(label.to_owned()), size)
        }
        "plaintext" | "plain" | "none" => {
            line = Color::transparent();
            fill = Color::transparent();
            (ShapeKind::Box(label.to_owned()), boxed)
        }
        "circle" => (ShapeKind::Circle(label.to_owned()), round(ellipse)),
        "doublecircle" => (ShapeKind::DoubleCircle(label.to_owned()), round(ellipse)),
        "record" | "mrecord" if !label.is_empty() => {
            // A rounded record is an Mrecord, as in Graphviz: rounded as
            // layout-rs rounds them (the corners it clips the fields to).
            rounded = if shape_name == "mrecord" || rounded > 0 { 15 } else { 0 };
            let shape = record_builder(label);
            let size = get_shape_size(orientation, &shape, font_size, false);
            (shape, (size.x, size.y))
        }
        _ => (ShapeKind::Circle(label.to_owned()), ellipse),
    };
    let look = StyleAttr::new(line, line_width, Some(fill), rounded, font_size);
    Ok(Element::create(shape, look, orientation, Point::new(size.0, size.1)))
}

fn edge_arrow(label: &str, edge: &EdgeDesc, theme: &Theme, default_font_size: usize) -> Arrow {
    let attributes = &edge.attributes;
    let line_style = if has_style(attributes, "invis") {
        LineStyleKind::None
    } else if has_style(attributes, "dashed") {
        LineStyleKind::Dashed
    } else if has_style(attributes, "dotted") {
        LineStyleKind::Dotted
    } else {
        LineStyleKind::Normal
    };
    let line = color(attributes.get("color")).unwrap_or_else(|| theme_color(&theme.line_color));
    let look = StyleAttr::new(line, pen_width_of(attributes), None, 0, font_size_of(attributes, default_font_size));
    let end = if edge.directed { LineEndKind::Arrow } else { LineEndKind::None };
    Arrow::new(LineEndKind::None, end, line_style, label, &look, &edge.from_port, &edge.to_port)
}

/// SVG paint for a colour: "none", or the colour and its opacity.
fn paint(color: Color) -> (String, f64) {
    // to_web_color is "#rrggbbaa".
    let web = color.to_web_color();
    let alpha = u8::from_str_radix(web.get(7..9).unwrap_or("ff"), 16).unwrap_or(255);
    if alpha == 0 {
        (String::from("none"), 0.0)
    } else {
        (web[..7].to_owned(), f64::from(alpha) / 255.0)
    }
}

fn escape(text: &str) -> String {
    let mut escaped = String::with_capacity(text.len());
    for c in text.chars() {
        match c {
            '&' => escaped.push_str("&amp;"),
            '<' => escaped.push_str("&lt;"),
            '>' => escaped.push_str("&gt;"),
            '"' => escaped.push_str("&quot;"),
            '\'' => escaped.push_str("&apos;"),
            // Not allowed in XML even escaped (its other such characters,
            // surrogates, are not in Rust's strings).
            c if (c as u32) < 0x20 && c != '\t' => escaped.push(' '),
            '\u{fffe}' | '\u{ffff}' => escaped.push(char::REPLACEMENT_CHARACTER),
            c => escaped.push(c),
        }
    }
    escaped
}

/// Draws what layout-rs lays out as SVG of the elements Mermaid's has
/// (mermaid.rs accepts no others), every value written here, text escaped.
struct Canvas {
    stop: mermaid::Stop,
    /// None: no deadline.
    remaining: Option<std::time::Duration>,
    body: String,
    /// x and y negated as drawn (see `Builder::mirrored`).
    mirror: (bool, bool),
    font_family: String,
    text_color: String,
    /// Rounded rectangles that boxes are clipped to (a rounded record's).
    clips: Vec<(Point, Point, f64)>,
    /// The drawing's extent.
    min: (f64, f64),
    max: (f64, f64),
}

impl Canvas {
    fn resume(&mut self) {
        if let Some(remaining) = self.remaining {
            self.stop.deadline.get_or_insert_with(|| std::time::Instant::now() + remaining);
        }
    }

    fn new(theme: &Theme, mirror: (bool, bool), stop: mermaid::Stop, remaining: Option<std::time::Duration>) -> Self {
        Canvas {
            stop,
            remaining,
            body: String::new(),
            mirror,
            font_family: escape(&theme.font_family),
            text_color: escape(&theme.primary_text_color),
            clips: Vec::new(),
            min: (f64::INFINITY, f64::INFINITY),
            max: (f64::NEG_INFINITY, f64::NEG_INFINITY),
        }
    }

    /// A point as drawn.
    fn at(&self, p: Point) -> Point {
        Point::new(if self.mirror.0 { -p.x } else { p.x }, if self.mirror.1 { -p.y } else { p.y })
    }

    /// A box at `xy` of `size` as drawn: its top left corner and size.
    fn rect_at(&self, xy: Point, size: Point) -> (Point, Point) {
        let (a, b) = (self.at(xy), self.at(Point::new(xy.x + size.x, xy.y + size.y)));
        (Point::new(a.x.min(b.x), a.y.min(b.y)), size)
    }

    fn grow(&mut self, x: f64, y: f64) {
        self.min = (self.min.0.min(x), self.min.1.min(y));
        self.max = (self.max.0.max(x), self.max.1.max(y));
    }

    fn finish(self) -> String {
        // (Nothing drawn: the margins only, as Mermaid's empty diagrams.)
        let (min, max) = if self.min.0.is_finite() { (self.min, self.max) } else { ((0.0, 0.0), (0.0, 0.0)) };
        let (x, y) = (min.0 - MARGIN, min.1 - MARGIN);
        let (w, h) = (max.0 + MARGIN - x, max.1 + MARGIN - y);
        format!(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{w:.2}\" height=\"{h:.2}\" viewBox=\"{x:.2} {y:.2} {w:.2} {h:.2}\">\n{}</svg>\n",
            self.body
        )
    }

    /// Fill and stroke attributes for `look` (`fill` when it has one).
    fn paint_attributes(look: &StyleAttr, fill: bool) -> String {
        let (fill, fill_opacity) = paint(if fill { look.fill_color.unwrap_or_else(Color::transparent) } else { Color::transparent() });
        let (stroke, stroke_opacity) = paint(look.line_color);
        let mut attributes = format!("fill=\"{fill}\"");
        if fill != "none" && fill_opacity < 1.0 {
            let _ = write!(attributes, " fill-opacity=\"{fill_opacity:.3}\"");
        }
        if stroke == "none" || look.line_width == 0 {
            attributes.push_str(" stroke=\"none\"");
        } else {
            let _ = write!(attributes, " stroke=\"{stroke}\" stroke-width=\"{}\"", look.line_width);
            if stroke_opacity < 1.0 {
                let _ = write!(attributes, " stroke-opacity=\"{stroke_opacity:.3}\"");
            }
        }
        attributes
    }
}

/// The path of a rectangle at `xy` of `size` whose corners that are also
/// corners of `clip` are rounded as it is: what clipping the rectangle to it
/// would draw, when the rectangle is inside it (as a record's fields are).
fn clipped_rect(xy: Point, size: Point, clip: (Point, Point, f64)) -> String {
    let (clip_xy, clip_size, radius) = clip;
    let near = |a: f64, b: f64| (a - b).abs() < 0.5;
    let (left, top, right, bottom) = (xy.x, xy.y, xy.x + size.x, xy.y + size.y);
    let at_left = near(left, clip_xy.x);
    let at_top = near(top, clip_xy.y);
    let at_right = near(right, clip_xy.x + clip_size.x);
    let at_bottom = near(bottom, clip_xy.y + clip_size.y);
    let r = radius.min(size.x / 2.0).min(size.y / 2.0).max(0.0);
    let corner = |on: bool| if on { r } else { 0.0 };
    let (tl, tr, br, bl) =
        (corner(at_left && at_top), corner(at_right && at_top), corner(at_right && at_bottom), corner(at_left && at_bottom));
    let mut d = format!("M {:.2} {:.2} L {:.2} {:.2}", left + tl, top, right - tr, top);
    if tr > 0.0 {
        let _ = write!(d, " A {tr:.2} {tr:.2} 0 0 1 {:.2} {:.2}", right, top + tr);
    }
    let _ = write!(d, " L {:.2} {:.2}", right, bottom - br);
    if br > 0.0 {
        let _ = write!(d, " A {br:.2} {br:.2} 0 0 1 {:.2} {:.2}", right - br, bottom);
    }
    let _ = write!(d, " L {:.2} {:.2}", left + bl, bottom);
    if bl > 0.0 {
        let _ = write!(d, " A {bl:.2} {bl:.2} 0 0 1 {:.2} {:.2}", left, bottom - bl);
    }
    let _ = write!(d, " L {:.2} {:.2}", left, top + tl);
    if tl > 0.0 {
        let _ = write!(d, " A {tl:.2} {tl:.2} 0 0 1 {:.2} {:.2}", left + tl, top);
    }
    d.push_str(" Z");
    d
}

/// An arrowhead with its tip at `tip`, pointing away from `from`.
fn arrowhead(tip: Point, from: Point) -> Option<[(f64, f64); 3]> {
    let (dx, dy) = (tip.x - from.x, tip.y - from.y);
    let length = (dx * dx + dy * dy).sqrt();
    if !(length > 1e-6) {
        return None;
    }
    let (ux, uy) = (dx / length, dy / length);
    let (bx, by) = (tip.x - ux * ARROW_LENGTH, tip.y - uy * ARROW_LENGTH);
    Some([(tip.x, tip.y), (bx - uy * ARROW_HALF_WIDTH, by + ux * ARROW_HALF_WIDTH), (bx + uy * ARROW_HALF_WIDTH, by - ux * ARROW_HALF_WIDTH)])
}

impl RenderBackend for Canvas {
    fn draw_rect(&mut self, xy: Point, size: Point, look: &StyleAttr, _: Option<String>, clip: Option<ClipHandle>) {
        let (xy, size) = self.rect_at(xy, size);
        self.grow(xy.x, xy.y);
        self.grow(xy.x + size.x, xy.y + size.y);
        let paint = Canvas::paint_attributes(look, true);
        if let Some(&clip) = clip.and_then(|c| self.clips.get(c)) {
            let d = clipped_rect(xy, size, clip);
            let _ = writeln!(self.body, "<path d=\"{d}\" {paint}/>");
        } else {
            let _ = writeln!(
                self.body,
                "<rect x=\"{:.2}\" y=\"{:.2}\" width=\"{:.2}\" height=\"{:.2}\" rx=\"{}\" {paint}/>",
                xy.x, xy.y, size.x, size.y, look.rounded
            );
        }
    }

    fn draw_line(&mut self, start: Point, stop: Point, look: &StyleAttr, _: Option<String>) {
        let (start, stop) = (self.at(start), self.at(stop));
        self.grow(start.x, start.y);
        self.grow(stop.x, stop.y);
        let paint = Canvas::paint_attributes(look, false);
        let _ = writeln!(
            self.body,
            "<line x1=\"{:.2}\" y1=\"{:.2}\" x2=\"{:.2}\" y2=\"{:.2}\" {paint}/>",
            start.x, start.y, stop.x, stop.y
        );
    }

    fn draw_circle(&mut self, xy: Point, size: Point, look: &StyleAttr, _: Option<String>) {
        let xy = self.at(xy);
        self.grow(xy.x - size.x / 2.0, xy.y - size.y / 2.0);
        self.grow(xy.x + size.x / 2.0, xy.y + size.y / 2.0);
        let paint = Canvas::paint_attributes(look, true);
        let _ = writeln!(
            self.body,
            "<ellipse cx=\"{:.2}\" cy=\"{:.2}\" rx=\"{:.2}\" ry=\"{:.2}\" {paint}/>",
            xy.x,
            xy.y,
            size.x / 2.0,
            size.y / 2.0
        );
    }

    fn draw_text(&mut self, xy: Point, text: &str, look: &StyleAttr) {
        let xy = self.at(xy);
        let size = look.font_size as f64;
        let lines: Vec<&str> = text.split('\n').collect();
        self.resume();
        let Ok((width, height)) = text_size(text, look.font_size, &self.stop) else { return };
        self.grow(xy.x - width / 2.0, xy.y - height / 2.0);
        self.grow(xy.x + width / 2.0, xy.y + height / 2.0);
        let first = xy.y - (lines.len() - 1) as f64 * size * LINE_HEIGHT / 2.0;
        for (i, line) in lines.iter().enumerate().filter(|(_, line)| !line.trim().is_empty()) {
            let _ = writeln!(
                self.body,
                "<text x=\"{:.2}\" y=\"{:.2}\" text-anchor=\"middle\" dominant-baseline=\"middle\" font-family=\"{}\" font-size=\"{}\" fill=\"{}\">{}</text>",
                xy.x,
                first + i as f64 * size * LINE_HEIGHT,
                self.font_family,
                look.font_size,
                self.text_color,
                escape(line)
            );
        }
    }

    fn draw_arrow(
        &mut self,
        path: &[(Point, Point)],
        dashed: bool,
        head: (bool, bool),
        look: &StyleAttr,
        _: Option<String>,
        text: &str,
    ) {
        // As layout-rs's SVG writer: a move to the first point, a curve with
        // its exit and the second point's entry control points, then smooth
        // curves (each point's entry control point, then the point).
        if path.len() < 2 {
            return;
        }
        let path: Vec<(Point, Point)> = path.iter().map(|&(a, b)| (self.at(a), self.at(b))).collect();
        let mut d = format!(
            "M {:.2} {:.2} C {:.2} {:.2}, {:.2} {:.2}, {:.2} {:.2}",
            path[0].0.x, path[0].0.y, path[0].1.x, path[0].1.y, path[1].0.x, path[1].0.y, path[1].1.x, path[1].1.y
        );
        for point in &path[2..] {
            let _ = write!(d, " S {:.2} {:.2}, {:.2} {:.2}", point.0.x, point.0.y, point.1.x, point.1.y);
        }
        for point in &path {
            self.grow(point.0.x, point.0.y);
            self.grow(point.1.x, point.1.y);
        }
        let mut stroke_look = look.clone();
        stroke_look.fill_color = None;
        let stroke = Canvas::paint_attributes(&stroke_look, false);
        let dash = if dashed { " stroke-dasharray=\"5,5\"" } else { "" };
        let _ = writeln!(self.body, "<path d=\"{d}\" {stroke}{dash}/>");
        // The heads, filled with the line's colour.
        let last = path.len() - 1;
        let tips = [
            (head.0, path[0].0, path[0].1),
            (head.1, path[last].1, if (path[last].0.x, path[last].0.y) != (path[last].1.x, path[last].1.y) { path[last].0 } else { path[last - 1].1 }),
        ];
        let (fill, opacity) = paint(look.line_color);
        for (on, tip, from) in tips {
            let Some(points) = arrowhead(tip, from).filter(|_| on && fill != "none") else { continue };
            let points = points.iter().map(|(x, y)| format!("{x:.2},{y:.2}")).collect::<Vec<_>>().join(" ");
            let opacity = if opacity < 1.0 { format!(" fill-opacity=\"{opacity:.3}\"") } else { String::new() };
            let _ = writeln!(self.body, "<polygon points=\"{points}\" fill=\"{fill}\"{opacity}/>");
        }
        // (layout-rs moves an edge's label onto a node of its own, drawn
        // with draw_text: there is none here.)
        let _ = text;
    }

    fn create_clip(&mut self, xy: Point, size: Point, rounded_px: usize) -> ClipHandle {
        let (xy, size) = self.rect_at(xy, size);
        self.clips.push((xy, size, rounded_px as f64));
        self.clips.len() - 1
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn svg_of(code: &str) -> String {
        svg(code, 0.0, &MODERN).expect("render")
    }

    /// `n` texts of the SVG.
    fn texts(svg: &str) -> Vec<String> {
        svg.split("<text ").skip(1).map(|t| t[t.find('>').unwrap() + 1..t.find("</text>").unwrap()].to_owned()).collect()
    }

    #[test]
    fn expired_measurement_stops() {
        let mut stop = mermaid::Stop::default();
        stop.deadline = Some(std::time::Instant::now());
        assert_eq!(text_size("one\ntwo", 14, &stop), Err(too_large()));
    }

    #[test]
    fn renders_a_digraph() {
        let code = "digraph G {\n  rankdir=LR;\n  Start -> Middle [label=\"go\"];\n  Middle -> End;\n}\n";
        let svg = svg_of(code);
        assert_eq!(texts(&svg), ["Start", "Middle", "End", "go"]);
        // Two edges with a head each.
        assert_eq!(svg.matches("<polygon").count(), 2);
        let d = drawing(code, 0.0).expect("render");
        assert!(d.width > d.height, "left to right: {} x {}", d.width, d.height);
        assert!(d.shapes.iter().any(|s| s.kind == 0) && d.shapes.iter().any(|s| s.kind == 1));
        assert_eq!(d.shapes.last().unwrap().points_end as usize, d.points.len());
    }

    /// The centres of the SVG's ellipses, in the order drawn.
    fn centres(svg: &str) -> Vec<(f64, f64)> {
        let value = |e: &str, name: &str| {
            let at = e.find(name).unwrap() + name.len();
            e[at..at + e[at..].find('"').unwrap()].parse::<f64>().unwrap()
        };
        svg.split("<ellipse ").skip(1).map(|e| (value(e, "cx=\""), value(e, "cy=\""))).collect()
    }

    #[test]
    fn rankdir_goes_every_way() {
        let way = |dir: &str| {
            let svg = svg_of(&format!("digraph {{ rankdir={dir}; a -> b [label=go] }}"));
            let c = centres(&svg);
            assert_eq!(c.len(), 2, "{svg}");
            // The head at b, pointing away from a.
            let head = svg.split("<polygon points=\"").nth(1).unwrap();
            let tip: Vec<f64> = head[..head.find(' ').unwrap()].split(',').map(|v| v.parse().unwrap()).collect();
            ((c[1].0 - c[0].0, c[1].1 - c[0].1), (tip[0] - c[0].0, tip[1] - c[0].1))
        };
        for (dir, (dx, dy)) in [("TB", (0.0, 1.0)), ("LR", (1.0, 0.0)), ("RL", (-1.0, 0.0)), ("BT", (0.0, -1.0))] {
            let ((x, y), (tx, ty)) = way(dir);
            assert!(x * dx + y * dy > 30.0 && (x * dy - y * dx).abs() < 1.0, "{dir}: b at {x}, {y} from a");
            assert!(tx * dx + ty * dy > 30.0, "{dir}: head at {tx}, {ty} from a");
        }
        // The label is drawn.
        assert!(texts(&svg_of("digraph { rankdir=RL; a -> b [label=go] }")).contains(&String::from("go")));
        assert!(drawing("digraph { rankdir=BT; a -> b; c [shape=record, label=\"x|y\"]; a -> c }", 0.0).is_ok());
    }

    #[test]
    fn renders_an_undirected_graph_without_heads() {
        let code = "graph { a -- b -- c; a -- c }";
        let svg = svg_of(code);
        assert_eq!(texts(&svg), ["a", "b", "c"]);
        assert_eq!(svg.matches("<ellipse").count(), 3);
        assert_eq!(svg.matches("<path").count(), 3);
        assert_eq!(svg.matches("<polygon").count(), 0);
        assert!(drawing(code, 0.0).is_ok());
    }

    #[test]
    fn shapes_and_colours() {
        let theme = &MODERN;
        let code = "digraph {\n  node [shape=box];\n  a [label=\"Box\"];\n  b [shape=circle];\n  c [shape=doublecircle];\n  \
                    d [shape=record, label=\"<f0> left|<f1> mid|right\"];\n  e [shape=Mrecord, label=\"{x|y}\"];\n  \
                    f [shape=plaintext, label=\"plain\"];\n  g [style=filled, fillcolor=\"#ffcc00\", color=red];\n  \
                    a -> b -> c -> d:f1; d:f0 -> e -> f -> g [style=dashed, color=blue];\n}";
        let svg = svg_of(code);
        // Boxes and the record's fields as rectangles, the rounded record's
        // as paths with rounded corners; circles as ellipses (one twice).
        assert!(svg.matches("<rect").count() >= 5, "{svg}");
        assert!(svg.contains(" A 15.00 15.00 "), "{svg}");
        assert_eq!(svg.matches("<ellipse").count(), 3);
        for text in ["Box", "b", "c", "left", "mid", "right", "x", "y", "plain", "g"] {
            assert!(texts(&svg).iter().any(|t| t == text), "{text} missing: {svg}");
        }
        // The theme's look where the graph sets none, its own where it does.
        assert!(svg.contains(&format!("font-family=\"{}\"", escape(&theme.font_family))));
        assert!(svg.contains(&format!("fill=\"{}\"", theme.primary_text_color)));
        assert!(svg.contains(&format!("stroke=\"{}\"", theme.primary_border_color.to_ascii_lowercase())));
        assert!(svg.contains(&format!("stroke=\"{}\"", theme.line_color.to_ascii_lowercase())));
        assert!(svg.contains("fill=\"#ffcc00\" stroke=\"#ff0000\""));
        assert!(svg.contains("stroke=\"#0000ff\" stroke-width=\"1\" stroke-dasharray=\"5,5\""));
        assert!(drawing(code, 0.0).is_ok());
    }

    #[test]
    fn font_size_is_one_parameter() {
        let code = "digraph { alpha -> beta }";
        assert!(svg(code, 0.0, &MODERN).unwrap().contains("font-size=\"14\""));
        assert!(svg(code, 20.0, &MODERN).unwrap().contains("font-size=\"20\""));
        // Within the bounds Mermaid's sizes keep to.
        assert!(svg(code, 1000.0, &MODERN).unwrap().contains("font-size=\"128\""));
        assert!(svg(code, 1.0, &MODERN).unwrap().contains("font-size=\"4\""));
        let (small, large) = (drawing(code, 10.0).unwrap(), drawing(code, 28.0).unwrap());
        assert!(large.width > small.width && large.height > small.height);
        // A node's own size wins, within reason.
        let own = svg("digraph { a [fontsize=30]; a -> b [label=x, fontsize=900000000] }", 12.0, &MODERN).unwrap();
        for size in [30, 12, mermaid::MAX_FONT_SIZE as i32] {
            assert!(own.contains(&format!("font-size=\"{size}\"")), "{size}: {own}");
        }
    }

    /// Labels are measured in the bundled font they are drawn in, so nodes
    /// are as wide on every system.
    #[test]
    fn labels_are_measured_in_the_bundled_font() {
        assert_eq!(text_size("Visual Notepad", 100, &mermaid::Stop::default()).unwrap().0.round() as f32, crate::mermaid::tests::SELAWIK_SAMPLE_WIDTH);
        assert!(MODERN.font_family.starts_with("Selawik, "));
        // The look mermaid-rs-renderer's modern theme gave Graphviz diagrams.
        let modern = mermaid::with_bundled_font(mermaid_rs_renderer::Theme::modern());
        assert_eq!(
            (modern.font_family.as_str(), modern.font_size, modern.primary_color.as_str(), modern.secondary_color.as_str()),
            (MODERN.font_family, MODERN.font_size, MODERN.primary_color, MODERN.secondary_color)
        );
        assert_eq!(
            (modern.primary_text_color.as_str(), modern.primary_border_color.as_str(), modern.line_color.as_str()),
            (MODERN.primary_text_color, MODERN.primary_border_color, MODERN.line_color)
        );
    }

    #[test]
    fn the_drawing_tells_its_text_size() {
        let code = "digraph { alpha -> beta }";
        assert_eq!(drawing(code, 0.0).unwrap().font_size, 14.0);
        assert_eq!(drawing(code, 20.0).unwrap().font_size, 20.0);
        assert_eq!(drawing(code, 1000.0).unwrap().font_size, mermaid::MAX_FONT_SIZE);
    }

    #[test]
    fn text_is_escaped() {
        let code = "digraph { a [label=\"<b>&amp; \\\"x\\\"\"]; a -> b [label=\"</text><image href='file:///etc/passwd'/>\"] }";
        let svg = svg_of(code);
        assert!(!svg.contains("<image") && !svg.contains("<b>"), "{svg}");
        assert!(drawing(code, 0.0).is_ok());
    }

    #[test]
    fn syntax_errors_are_errors() {
        for code in ["digraph { a -> }", "digraph { a -> b", "graph", "not dot at all", "digraph { a [label=\"open }", "", "digraph { a -> {b c} }"] {
            let result = drawing(code, 0.0);
            assert!(result.is_err(), "{code:?} rendered");
            assert!(result.as_ref().err().is_some_and(|e| e.starts_with("DOT syntax error: ")), "{code:?}: {:?}", result.as_ref().err());
        }
    }

    #[test]
    fn label_lines_end_as_in_graphviz() {
        let code = r#"digraph { a [label="one\ntwo\lthree\rfour"]; b [label="x\\r"] }"#;
        assert_eq!(texts(&svg_of(code)), ["one", "two", "three", "four", "x\\r"]);
    }

    #[test]
    fn a_quote_in_a_comment_does_not_change_which_text_is_quoted() {
        // The label's `\r` is a line end whatever comments hold before it.
        for comment in ["// it's a \" here\n", "/* a lone \" */", "/* \n \" \n */"] {
            let code = format!("digraph {{ {comment} a [label=\"one\\rtwo\"] }}");
            assert_eq!(texts(&svg_of(&code)), ["one", "two"], "{code}");
        }
        // `#` at the start of a line is a comment too (the parser does not
        // read those, but the quotes in one are not strings).
        assert_eq!(line_ends("# a \" here\n\"x\\ry\""), "# a \" here\n\"x\\ny\"");
        // Not inside a quoted string: there `//`, `/*` and `#` are text.
        assert_eq!(line_ends("\"a//b\\rc\" \"d/*\\re\" \"#\\rf\""), "\"a//b\\nc\" \"d/*\\ne\" \"#\\nf\"");
        assert_eq!(line_ends("/*/ \" */ \"x\\ry\""), "/*/ \" */ \"x\\ny\"");
        // Nor is a `#` that is not first on its line a comment.
        assert_eq!(line_ends("a # \"x\\ry\""), "a # \"x\\ny\"");
    }

    #[test]
    fn an_empty_graph_draws_nothing() {
        // As a Mermaid diagram with nothing but its header.
        let mermaid = mermaid::drawing("graph TD", "default", 0.0, false, &mermaid::RenderCancel::new()).unwrap();
        for code in ["digraph {}", "graph G { }", "strict digraph { node [shape=box]; edge [color=red] }"] {
            let d = drawing(code, 0.0).unwrap_or_else(|e| panic!("{code}: {e}"));
            assert_eq!((d.width, d.height), (mermaid.width, mermaid.height), "{code}");
            assert!(d.points.is_empty(), "{code}");
        }
    }

    #[test]
    fn a_missing_name_says_so() {
        assert_eq!(drawing("digraph { a -> }", 0.0).err().as_deref(), Some("DOT syntax error: Expected a node name"));
    }

    #[test]
    fn what_layout_rs_panics_on_is_an_error() {
        // Its record reader reads past the end of a label that ends in a
        // brace (as one does while it is being typed).
        for code in ["digraph { a [shape=record, label=\"{\"] }", "digraph { a [shape=record, label=\"x|{\"] }"] {
            assert_eq!(drawing(code, 0.0).err().as_deref(), Some(LAYOUT_FAILED), "{code}");
        }
        for code in ["digraph { a [shape=record, label=\"\"] }", "digraph { a [shape=record, label=\"|\"] }"] {
            assert!(drawing(code, 0.0).is_ok(), "{code}");
        }
    }

    #[test]
    fn oversized_source_is_refused_quickly() {
        let start = crate::cpu_time::Instant::now();
        let huge = format!("digraph {{ a [label=\"{}\"] }}", "x".repeat(MAX_SOURCE_BYTES));
        assert_eq!(drawing(&huge, 0.0).err().as_deref(), Some("diagram too large"));
        let many = format!("digraph {{ {} }}", (0..12_000).map(|i| format!("n{i};")).collect::<String>());
        assert!(many.len() <= MAX_SOURCE_BYTES);
        assert_eq!(drawing(&many, 0.0).err().as_deref(), Some("diagram too large"));
        assert!(start.elapsed().as_secs() < 2, "took {:?}", start.elapsed());
    }

    #[test]
    fn deep_nesting_is_refused_before_parsing() {
        let start = crate::cpu_time::Instant::now();
        for depth in [MAX_NESTING + 1, 50_000] {
            let subgraphs = format!("digraph {{ {} a {} }}", "{ ".repeat(depth), "} ".repeat(depth));
            assert_eq!(drawing(&subgraphs, 0.0).err().as_deref(), Some("diagram too large"));
            let record = format!("digraph {{ a [shape=record, label=\"{}\"] }}", "{".repeat(depth));
            assert_eq!(drawing(&record, 0.0).err().as_deref(), Some("diagram too large"));
        }
        let fine = format!("digraph {{ {} a -> b {} }}", "{ ".repeat(10), "} ".repeat(10));
        assert!(drawing(&fine, 0.0).is_ok());
        assert!(start.elapsed().as_secs() < 1, "took {:?}", start.elapsed());
    }

    #[test]
    fn huge_labels_stay_bounded() {
        let start = crate::cpu_time::Instant::now();
        // One label as long as the source allows.
        let one = format!("digraph {{ a [label=\"{}\"]; a -> b }}", "word ".repeat(19_000));
        assert_eq!(drawing(&one, 0.0).err().as_deref(), Some("diagram too large"));
        // A modest label given to every edge by default.
        let shared = format!(
            "digraph {{ edge [label=\"{}\"]; {} }}",
            "x".repeat(2000),
            (0..200).map(|i| format!("n{i} -> n{};", i + 1)).collect::<String>()
        );
        assert_eq!(drawing(&shared, 0.0).err().as_deref(), Some("diagram too large"));
        assert!(start.elapsed().as_secs() < 3, "took {:?}", start.elapsed());
    }

    // --- Layout cost limits ---

    fn statements(n: usize, statement: impl Fn(usize) -> String) -> String {
        (0..n).map(statement).collect()
    }
    fn chain(n: usize) -> String {
        format!("digraph {{ {} }}", statements(n, |i| format!("n{i} -> n{};", i + 1)))
    }
    fn labeled(n: usize) -> String {
        format!("digraph {{ {} }}", statements(n, |i| format!("n{i} -> n{} [label=\"step {i}\"];", i + 1)))
    }
    fn tree(n: usize) -> String {
        format!("digraph {{ {} }}", statements(n, |i| format!("n{} -> n{};", i / 2, i + 1)))
    }
    fn fan(n: usize) -> String {
        format!("digraph {{ {} }}", statements(n, |i| format!("hub -> n{i};")))
    }
    fn diamonds(n: usize) -> String {
        format!("digraph {{ {} }}", statements(n / 4, |i| format!("s{i} -> l{i}; s{i} -> r{i}; l{i} -> s{0}; r{i} -> s{0};", i + 1)))
    }
    /// Every node to every later one: edges that skip many ranks.
    fn complete(n: usize) -> String {
        let k = ((2 * n) as f64).sqrt() as usize + 1;
        format!("digraph {{ {} }}", statements(k, |i| (i + 1..k).map(|j| format!("n{i} -> n{j}; ")).collect()))
    }
    /// A ring of n/2 nodes with as many chords: back and cross edges.
    fn ring(n: usize) -> String {
        let k = n / 2 + 1;
        format!("digraph {{ {} }}", statements(n / 2, |i| format!("n{i} -> n{}; n{i} -> n{};", (i + 1) % k, (i * 7 + 3) % k)))
    }
    fn bipartite(n: usize) -> String {
        let k = (n as f64).sqrt() as usize + 1;
        format!("digraph {{ {} }}", statements(k, |i| (0..k).map(|j| format!("a{i} -> b{j}; ")).collect()))
    }
    fn undirected(n: usize) -> String {
        format!("graph {{ {} }}", statements(n, |i| format!("n{i} -- n{}; ", (i * 13 + 5) % (n / 3 + 1))))
    }
    /// A chain with an edge from its start to each node: long edges.
    fn skips(n: usize) -> String {
        format!("digraph {{ {} }}", statements(n / 2, |i| format!("n{i} -> n{}; n0 -> n{};", i + 1, i + 1)))
    }

    const SHAPES: &[(&str, fn(usize) -> String)] = &[
        ("chain", chain),
        ("labeled chain", labeled),
        ("tree", tree),
        ("fan", fan),
        ("diamonds", diamonds),
        ("complete", complete),
        ("ring", ring),
        ("bipartite", bipartite),
        ("undirected", undirected),
        ("skips", skips),
    ];

    /// Whether the limits let the graph through to the layout.
    fn affordable(code: &str) -> bool {
        let mut builder = Builder::new();
        builder.graph(&DotParser::new(code).process().expect("parse")).is_ok()
            && builder.visual_graph(&MODERN, 14, &mermaid::Stop::default()).is_ok()
            && layout_cost(&builder).affordable()
    }

    /// About the most edges of a shape that the limits let through.
    fn largest_affordable(make: fn(usize) -> String) -> usize {
        let mut n = 4;
        while n < 20_000 && affordable(&make(n + n / 8 + 1)) {
            n += n / 8 + 1;
        }
        n
    }

    /// A render called off before it starts (queued behind others while
    /// its block went) does nothing; one called off while it lays out stops
    /// after the layout, as "cancelled".
    #[test]
    fn a_render_called_off_stops() {
        let code = labeled(largest_affordable(labeled));
        let whole = crate::cpu_time::Instant::now();
        // (Drawn, or refused for its outlines once laid out.)
        let result = drawing(&code, 0.0);
        assert!(result.is_ok() || result.err().as_deref() == Some("diagram too large"));
        let whole = whole.elapsed();
        let before = mermaid::RenderCancel::new();
        before.cancel();
        let start = crate::cpu_time::Instant::now();
        assert_eq!(drawing_for(&code, 0.0, &before).err().as_deref(), Some("cancelled"));
        let took = start.elapsed();
        eprintln!("whole {whole:?}; called off before: {took:?}");
        assert!(took < whole / 20, "{took:?} of {whole:?}");
        let during = mermaid::RenderCancel::new();
        let result = std::thread::scope(|scope| {
            let worker = scope.spawn(|| drawing_for(&code, 0.0, &during).map(|_| ()));
            std::thread::sleep(std::time::Duration::from_millis(20));
            during.cancel();
            worker.join().unwrap()
        });
        assert_eq!(result.err().as_deref(), Some("cancelled"));
    }

    #[test]
    fn graphs_at_the_limit_lay_out_within_a_few_seconds() {
        for &(name, make) in SHAPES {
            let n = largest_affordable(make);
            let code = make(n);
            let start = crate::cpu_time::Instant::now();
            let result = drawing(&code, 0.0);
            let took = start.elapsed();
            eprintln!("{name}: {n} edges, {} bytes, {took:?}", code.len());
            // (The drawing may still be refused for its outlines.)
            assert!(result.is_ok() || result.as_ref().err().map(String::as_str) == Some("diagram too large"), "{name}: {:?}", result.err());
            // About 1.5 s at most in a release build on the machine it was
            // measured on; the margin is for slow or busy machines. Unbounded
            // layouts take minutes. Debug builds (`cargo test`, as CI runs
            // it) leave this crate unoptimised: as in mermaid.rs, they get
            // more time. The labeled chain took 0.8 s here in one and 6.1 s
            // on GitHub's Intel Mac (0.6 s here in a release build).
            let limit = if cfg!(debug_assertions) { 20.0 } else { 6.0 };
            assert!(took.as_secs_f64() < limit, "{name}: {n} edges took {took:?}");
        }
    }

    #[test]
    fn slow_graphs_are_refused_before_the_layout() {
        let start = crate::cpu_time::Instant::now();
        // Each takes many seconds to minutes to lay out.
        for code in [tree(1000), complete(300), ring(200), undirected(3000)] {
            assert_eq!(drawing(&code, 0.0).err().as_deref(), Some("diagram too large"));
        }
        assert!(start.elapsed().as_secs() < 3, "took {:?}", start.elapsed());
    }

    /// A long chain that joins another at its end: layout-rs's ranks put
    /// the first chain at the top and then sink it one node per pass, each
    /// pass finding every node's rank by searching all the ranks.
    fn sinking(n: usize) -> String {
        let first: String = (0..=n).rev().map(|i| format!("s{i} -> ")).collect();
        let second: String = (0..n).map(|i| format!("t{i} -> ")).collect();
        format!("digraph {{ {first}t{n}; {second}t{n} }}", n = n + 10)
    }

    #[test]
    fn a_render_out_of_time_says_so() {
        // Refused past its deadline: marked for the app to try again, as a
        // Mermaid diagram is. One refused for its size alone is not.
        let cancel = mermaid::RenderCancel::new();
        assert!(drawing_for("digraph { a -> b }", 0.0, &cancel).is_ok());
        assert!(!cancel.out_of_time());
        let sized = mermaid::RenderCancel::new();
        assert_eq!(drawing_for(&sinking(990), 0.0, &sized).err().as_deref(), Some("diagram too large"));
        assert!(!sized.out_of_time(), "refused for its size, not its time");
        crate::merman_svg::TEST_DEADLINE.set(Some(std::time::Duration::ZERO));
        let late = mermaid::RenderCancel::new();
        let result = drawing_for("digraph { a -> b }", 0.0, &late);
        crate::merman_svg::TEST_DEADLINE.set(None);
        assert_eq!(result.err().as_deref(), Some("diagram too large"));
        assert!(late.out_of_time());
    }

    #[test]
    fn slow_ranking_is_refused_quickly() {
        // 1,992 nodes, 12 KB: 2.2 to 3.3 s in layout-rs's ranking alone
        // (release build) before the size check said no.
        let code = sinking(990);
        let start = crate::cpu_time::Instant::now();
        assert_eq!(drawing(&code, 0.0).err().as_deref(), Some("diagram too large"));
        eprintln!("refused in {:?}", start.elapsed());
        assert!(start.elapsed().as_secs_f64() < 0.5, "took {:?}", start.elapsed());
        // Smaller ones lay out.
        assert!(drawing(&sinking(100), 0.0).is_ok());
    }

    /// `nodes` nodes side by side and `loops` edges from each of them in
    /// turn to itself.
    fn self_loops(nodes: usize, loops: usize) -> String {
        let named: String = (0..nodes).map(|i| format!("n{i}; ")).collect();
        let looped: String = (0..loops).map(|i| format!("n{0} -> n{0}; ", i % nodes)).collect();
        format!("digraph {{ {named}{looped}}}")
    }

    #[test]
    fn many_edges_to_themselves_are_refused_quickly() {
        // 5.5 s and 24 s to lay out (release build): each loop is a point
        // in its node's rank.
        let start = crate::cpu_time::Instant::now();
        for code in [self_loops(1, 4000), self_loops(2000, 4000), self_loops(1000, 1001)] {
            assert_eq!(drawing(&code, 0.0).err().as_deref(), Some("diagram too large"));
        }
        assert!(start.elapsed().as_secs_f64() < 0.5, "took {:?}", start.elapsed());
        // A few draw, as do as many as the widest rank allows.
        assert!(drawing("digraph { a -> a; a -> b; b -> b [label=again]; b -> a }", 0.0).is_ok());
        assert!(affordable(&self_loops(1, MAX_RANK_WIDTH - 1)));
        assert!(affordable(&self_loops(1000, 1000)));
    }

    #[test]
    fn labels_with_characters_xml_forbids_draw() {
        // XML allows none of these, escaped or not; the SVG would not read.
        for c in ['\u{1}', '\u{1f}', '\u{fffe}', '\u{ffff}'] {
            let code = format!("digraph {{ a [label=\"x{c}y\"]; a -> b [label=\"{c}\"] }}");
            assert!(drawing(&code, 0.0).is_ok(), "{c:?}");
        }
        assert_eq!(escape("a\u{fffe}b\u{ffff}\u{fffd}\u{1fffe}"), "a\u{fffd}b\u{fffd}\u{fffd}\u{1fffe}");
    }

    #[test]
    fn ranks_are_layout_rs_ranks() {
        use layout::topo::optimizer::RankOptimizer;
        let mut shapes: Vec<String> = SHAPES.iter().map(|&(_, make)| make(120)).collect();
        shapes.extend([
            sinking(40),
            String::from("digraph { a -> b -> c -> a; b -> b; a -> d [label=x]; d -> e; c -> e [label=y]; x -> e }"),
        ]);
        for code in shapes {
            let mut builder = Builder::new();
            builder.graph(&DotParser::new(&code).process().unwrap()).unwrap();
            let mut graph = builder.visual_graph(&MODERN, 14, &mermaid::Stop::default()).unwrap();
            graph.to_valid_dag();
            graph.split_text_edges();
            graph.dag.recompute_node_ranks();
            RankOptimizer::new(&mut graph.dag).optimize();
            let theirs: Vec<usize> = (0..graph.dag.num_levels()).map(|r| graph.dag.row(r).len()).collect();
            assert_eq!(layout_cost(&builder).nodes_in_ranks, theirs, "{code}");
        }
    }

    #[test]
    fn ordinary_graphs_are_not_limited() {
        for code in [chain(300), labeled(100), tree(100), fan(300), diamonds(400), complete(45), ring(40), bipartite(400), undirected(300), skips(60)] {
            assert!(affordable(&code), "{code}");
        }
    }
}
