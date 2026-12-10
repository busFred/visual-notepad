//! Layout of flowcharts by the vendored mermaid-rs-renderer (see
//! vendor/mermaid-rs-renderer/README.md): sources sit one rank above their
//! targets, and diagrams that had no long detours are laid out as before.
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
