//! Layout of flowcharts by the vendored mermaid-rs-renderer (see
//! vendor/mermaid-rs-renderer/README.md): sources sit one rank above their
//! targets, and diagrams that had no long detours are laid out as before.
//! Labeled edges run straight to their target with the label beside them.
//!
//! "As before" is the crate's own original ranking, which the vendored copy
//! keeps behind `flowchart.source_ranks = false`; both run in this process
//! with the same fonts, so the comparison does not depend on the machine.

use mermaid_rs_renderer::{Layout, LayoutConfig, Theme, compute_layout, parse_mermaid_strict, render_svg};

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

fn config(source_ranks: bool) -> LayoutConfig {
    let mut config = LayoutConfig::default();
    config.flowchart.source_ranks = source_ranks;
    config
}

fn layout(code: &str, source_ranks: bool) -> Layout {
    let parsed = parse_mermaid_strict(code).expect("parse");
    compute_layout(&parsed.graph, &Theme::modern(), &config(source_ranks))
}

fn svg(code: &str, source_ranks: bool) -> String {
    let parsed = parse_mermaid_strict(code).expect("parse");
    let layout = compute_layout(&parsed.graph, &Theme::modern(), &config(source_ranks));
    render_svg(&layout, &Theme::modern(), &config(source_ranks))
}

fn total_edge_length(layout: &Layout) -> f32 {
    layout
        .edges
        .iter()
        .map(|edge| edge.points.windows(2).map(|p| (p[1].0 - p[0].0).abs() + (p[1].1 - p[0].1).abs()).sum::<f32>())
        .sum()
}

fn node<'a>(layout: &'a Layout, id: &str) -> &'a mermaid_rs_renderer::NodeLayout {
    layout.nodes.get(id).unwrap_or_else(|| panic!("no node {id}"))
}

/// Rank by rank, the nodes of a top-down chart are one `step` apart.
fn step(layout: &Layout) -> f32 {
    node(layout, "E").y - node(layout, "S").y
}

#[test]
fn sources_sit_one_rank_above_their_targets() {
    let l = layout(LOSS, true);
    let step = step(&l);
    for (source, target) in [("T", "CE"), ("R", "SE"), ("L2", "L"), ("S", "E")] {
        let gap = node(&l, target).y - node(&l, source).y;
        assert!((gap - step).abs() < 0.5, "{source} is {gap} above {target}, a rank is {step}");
    }
}

#[test]
fn the_loss_diagram_has_much_shorter_edges() {
    let before = total_edge_length(&layout(LOSS, false));
    let after = total_edge_length(&layout(LOSS, true));
    assert!(after < 0.5 * before, "edges {after} long, were {before}");
}

#[test]
fn left_to_right_charts_are_ranked_the_same_way() {
    let code = LOSS.replace("flowchart TD", "flowchart LR");
    let l = layout(&code, true);
    // Boxes differ in width, so compare the empty space between ranks.
    let space = |from: &str, to: &str| node(&l, to).x - (node(&l, from).x + node(&l, from).width);
    let (normal, lifted) = (space("S", "E"), space("L2", "L"));
    assert!((normal - lifted).abs() < 0.5, "L2 is {lifted} before L, a rank gap is {normal}");
}

#[test]
fn diagrams_that_had_no_long_detours_are_unchanged() {
    for (name, code) in [
        ("chain", "flowchart TD\nA-->B-->C-->D"),
        ("tree", "flowchart TD\nA-->B\nA-->C\nB-->D\nB-->E\nC-->F"),
        ("diamond", "flowchart TD\nA-->B\nA-->C\nB-->D\nC-->D"),
        ("cycle", "flowchart TD\nA-->B-->C-->A"),
        ("labels", "flowchart LR\nA[Start] -->|yes| B{Is it?}\nB -->|no| C[End]\nB --> D[Other]"),
    ] {
        assert_eq!(svg(code, true), svg(code, false), "{name} changed");
    }
}

/// Members of a subgraph, and what feeds a subgraph that has its own
/// direction, stay where the original ranking puts them.
#[test]
fn subgraphs_are_left_alone() {
    for (name, code) in [
        ("source inside", "flowchart TD\nsubgraph G[Group]\n a1[A one] --> a2[A two]\n s[Src member]\nend\nA[Start] --> B --> C --> D\ns --> D\na2 --> D"),
        ("source inside, left to right", "flowchart LR\nsubgraph G[Group]\n a --> b\n s\nend\nA --> B --> C --> D\ns --> D"),
        ("source feeding a turned subgraph", "flowchart TD\nsubgraph G[Group]\n direction LR\n s --> t --> u\n k\nend\nX --> u\nY --> k"),
        ("two subgraphs", "flowchart TD\nsubgraph G[Group]\n a --> b\nend\nsubgraph H[Other]\n c --> d --> e\nend\nG --> H"),
        ("source into a subgraph's source", "flowchart TD\nsubgraph G[Group]\n s[Src member] --> t[Tgt member]\n t --> u\nend\nA[Start] --> B --> C --> D\nA --> s"),
    ] {
        assert_eq!(svg(code, true), svg(code, false), "{name} changed");
    }
}

/// A plain source outside a subgraph is lifted as anywhere else.
#[test]
fn a_source_outside_a_subgraph_is_still_lifted() {
    let code = "flowchart TD\nX[Out src] --> t\nsubgraph G[Group]\n a --> b --> c --> t[Tgt]\nend\n";
    let (before, after) = (layout(code, false), layout(code, true));
    assert!(total_edge_length(&after) < 0.7 * total_edge_length(&before));
    let (x, b, t) = (node(&after, "X"), node(&after, "b"), node(&after, "t"));
    assert!(x.y > b.y && x.y < t.y, "X (y {}) should be next to c, between b ({}) and t ({})", x.y, b.y, t.y);
    // And it stays outside the box.
    let group = &after.subgraphs[0];
    assert!(x.x >= group.x + group.width || x.x + x.width <= group.x);
}

#[test]
fn odd_diagrams_still_lay_out() {
    for code in [
        "flowchart TD\nA-->A",
        "flowchart TD\nA-->B\nB-->A\nC-->A",
        "flowchart TD\nA\nB\nA-->C",
        "flowchart TD\nsubgraph G\n a-->b\nend\nG-->c\nX --> G",
        "flowchart TD\nsubgraph G\n subgraph H\n  a-->b\n end\n c\nend\nX-->b\nY-->c",
        "flowchart TD\nA-->B\nA-->C\nC-->D\nD-->B\nX-->D\nX-->B",
    ] {
        let l = layout(code, true);
        assert!(l.width.is_finite() && l.height.is_finite());
        assert!(l.nodes.values().all(|n| n.x.is_finite() && n.y.is_finite()), "{code}");
    }
}

/// A binary tree whose edges carry long labels. Each edge used to leave its
/// parent, run along the parent's border or far to the side, and come into
/// the child from the side, because the space kept for its own label was
/// put across its straight route (see item 3 of the vendored README).
const LABELED_TREE: &str = r#"flowchart TD
    S0["s0: parent count = 100"] -->|"left: 70 visits"| S1["s1: parent count = 69"]
    S0 -->|"right: 30 visits"| S2["s2: parent count = 29"]
    S1 -->|"left: 45 visits"| S3["s3"]
    S1 -->|"right: 24 visits"| S4["s4"]
    S2 -->|"left: 20 visits"| S5["s5"]
    S2 -->|"right: 9 visits"| S6["s6"]
"#;

type Rect = (f32, f32, f32, f32);

fn node_rect(n: &mermaid_rs_renderer::NodeLayout) -> Rect {
    (n.x, n.y, n.x + n.width, n.y + n.height)
}

fn label_rect(edge: &mermaid_rs_renderer::EdgeLayout) -> Option<Rect> {
    let (label, (x, y)) = (edge.label.as_ref()?, edge.label_anchor?);
    Some((x - label.width / 2.0, y - label.height / 2.0, x + label.width / 2.0, y + label.height / 2.0))
}

fn path_length(points: &[(f32, f32)]) -> f32 {
    points.windows(2).map(|p| (p[1].0 - p[0].0).abs() + (p[1].1 - p[0].1).abs()).sum()
}

/// Distance from a segment to a rectangle (0 when they touch or cross),
/// sampled finely enough for these layouts.
fn segment_rect_distance(a: (f32, f32), b: (f32, f32), r: Rect) -> f32 {
    let steps = ((b.0 - a.0).abs() + (b.1 - a.1).abs()).ceil().max(1.0) as usize;
    (0..=steps)
        .map(|i| {
            let t = i as f32 / steps as f32;
            let (x, y) = (a.0 + (b.0 - a.0) * t, a.1 + (b.1 - a.1) * t);
            let dx = (r.0 - x).max(0.0).max(x - r.2);
            let dy = (r.1 - y).max(0.0).max(y - r.3);
            (dx * dx + dy * dy).sqrt()
        })
        .fold(f32::MAX, f32::min)
}

fn path_rect_distance(points: &[(f32, f32)], r: Rect) -> f32 {
    points.windows(2).map(|p| segment_rect_distance(p[0], p[1], r)).fold(f32::MAX, f32::min)
}

/// Checks the tree's edges go straight from parent to child: out of the
/// parent's far side and into the child's near side along the main axis,
/// never doubling back, each label right beside its own edge and clear of
/// every other edge and node.
fn assert_tree_routes_cleanly(l: &Layout, left_to_right: bool) {
    for edge in &l.edges {
        let name = format!("{}->{}", edge.from, edge.to);
        let (from, to) = (node(l, &edge.from), node(l, &edge.to));
        let p = &edge.points;
        assert!(p.len() >= 2, "{name}: {p:?}");
        let (first, second, last, before_last) = (p[0], p[1], p[p.len() - 1], p[p.len() - 2]);
        // Main axis and cross axis, as (main, cross).
        let mc = |q: (f32, f32)| if left_to_right { (q.0, q.1) } else { (q.1, q.0) };
        let (from_lo, from_hi) = if left_to_right { (from.y, from.y + from.height) } else { (from.x, from.x + from.width) };
        let (to_lo, to_hi) = if left_to_right { (to.y, to.y + to.height) } else { (to.x, to.x + to.width) };
        let from_far = if left_to_right { from.x + from.width } else { from.y + from.height };
        let to_near = if left_to_right { to.x } else { to.y };

        // Leaves the parent's far side, along the main axis.
        assert!((mc(first).0 - from_far).abs() < 1.0, "{name} starts off the parent's far side: {p:?}");
        assert!(mc(first).1 > from_lo && mc(first).1 < from_hi, "{name} starts beside the parent: {p:?}");
        assert!((mc(second).1 - mc(first).1).abs() < 0.5 && mc(second).0 > mc(first).0 + 1.0,
            "{name} does not leave the parent straight out: {p:?}");
        // Enters the child's near side, along the main axis.
        assert!((mc(last).0 - to_near).abs() < 1.0, "{name} ends off the child's near side: {p:?}");
        assert!(mc(last).1 > to_lo && mc(last).1 < to_hi, "{name} ends beside the child: {p:?}");
        assert!((mc(before_last).1 - mc(last).1).abs() < 0.5 && mc(before_last).0 < mc(last).0 - 1.0,
            "{name} does not enter the child straight in: {p:?}");
        // No detour: as long as the straight-line steps between its ends.
        let direct = (last.0 - first.0).abs() + (last.1 - first.1).abs();
        assert!(path_length(p) <= direct + 1.0, "{name} is {} long for a {direct} step: {p:?}", path_length(p));

        // Its label sits right beside it...
        let rect = label_rect(edge).unwrap_or_else(|| panic!("{name} has no label"));
        let gap = path_rect_distance(p, rect);
        assert!(gap <= 24.0, "{name}'s label is {gap} from its edge: {rect:?}, {p:?}");
        // ...and clear of the other edges and of every node.
        for other in l.edges.iter().filter(|o| !std::ptr::eq(*o, edge)) {
            let d = path_rect_distance(&other.points, rect);
            assert!(d > 0.0, "{name}'s label {rect:?} lies on {}->{}", other.from, other.to);
        }
        for n in l.nodes.values() {
            let r = node_rect(n);
            let apart = rect.2 <= r.0 || r.2 <= rect.0 || rect.3 <= r.1 || r.3 <= rect.1;
            assert!(apart, "{name}'s label {rect:?} lies on node {}", n.id);
        }
    }
}

#[test]
fn a_labeled_tree_routes_each_edge_straight_to_its_child() {
    assert_tree_routes_cleanly(&layout(LABELED_TREE, true), false);
}

#[test]
fn a_labeled_left_to_right_tree_routes_each_edge_straight_to_its_child() {
    let code = LABELED_TREE.replace("flowchart TD", "flowchart LR");
    assert_tree_routes_cleanly(&layout(&code, true), true);
}

/// A label written as one quoted string is drawn without its quotes, as
/// mermaid.js draws it; quotes inside a label are kept.
#[test]
fn quoted_edge_labels_lose_their_quotes() {
    let label = |code: &str| {
        let parsed = parse_mermaid_strict(code).expect("parse");
        parsed.graph.edges[0].label.clone()
    };
    assert_eq!(label("flowchart TD\nA -->|\"left: 70 visits\"| B"), Some("left: 70 visits".into()));
    assert_eq!(label("flowchart TD\nA -->|plain| B"), Some("plain".into()));
    assert_eq!(label("flowchart TD\nA -->|say \"hi\" now| B"), Some("say \"hi\" now".into()));
    assert_eq!(label("flowchart TD\nA -- \"quoted\" --> B"), Some("quoted".into()));
    assert_eq!(label("flowchart TD\nA -->|\"\"| B"), None);
}
