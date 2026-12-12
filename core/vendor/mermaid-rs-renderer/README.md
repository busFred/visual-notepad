# mermaid-rs-renderer 0.3.1 (vendored, patched)

A copy of <https://github.com/1jehuang/mermaid-rs-renderer> 0.3.1 (MIT, see
`LICENSE`), used instead of the crates.io release through `[patch.crates-io]`
in `core/Cargo.toml`.

## What is here

Only what the build needs: `src/` and a trimmed `Cargo.toml`. Left out: the
command-line tool (`src/cli.rs`, `src/main.rs`, and with them the `clap`
dependency), tests, examples, benchmarks and docs. The `cli` feature is
declared empty so `lib.rs` still compiles; do not enable it.

## What was changed, and why

1. **Flowchart sources are ranked next to their targets**
   (`src/layout/flowchart/manual_layout.rs`, `lift_source_ranks`; switch
   `flowchart.source_ranks` in `src/config.rs`, on by default).

   The crate ranks nodes by longest path from the nodes nothing points to, so
   every such "source" lands in rank 0, however deep its target is. In a
   diagram like a loss function, where `T --> CE` and `CE` is three ranks
   down, the edge crosses three ranks and runs round every node between.
   Mermaid.js puts a source one rank above its target. This does the same:
   after ranking, each source moves down to the rank before its nearest
   target (never up, never past a target).

   Measured on the loss-function diagram in `core/tests/mermaid_layout.rs`
   (edge length, nodes and boxes unchanged): 2493 to 882, 65% shorter. Chains,
   trees, diamonds and cycles come out byte-identical.

   Left alone on purpose: nodes inside a subgraph, and sources that feed a
   member of a subgraph with its own `direction`. Tried without that rule:
   a source inside a subgraph moved away from its siblings and stretched the
   box (in one case a longer layout), and a source feeding a `direction LR`
   subgraph in a `TD` chart ended up below the subgraph with its edge running
   through it, because there a member's rank says nothing about where it is
   drawn. A source outside any subgraph that feeds a plain subgraph is lifted
   as anywhere else, which shortens its edge and keeps it outside the box.

   Compared with the first tested patch: an edge to a node that has no rank is
   skipped instead of indexing the map (which could panic), and the subgraph
   rule above is new.

   Setting `flowchart.source_ranks = false` gives the original ranking; the
   tests use that to show what stays the same.

2. **Text can be measured with the app's own fonts**
   (`src/text_metrics.rs`, `set_font_database`; exported with
   `measure_text_width` from `src/lib.rs`).

   The crate measures text with a font database of its own, filled from the
   system's fonts, and caches the face found for each family list on disk
   (`~/.cache/mmdr/font-cache`). The app draws diagram text in its bundled
   Selawik on every system, so layout must measure with that font too, not
   with whatever the system has: `set_font_database` hands the crate the
   app's database (bundled fonts first, system fonts behind them) and turns
   the disk cache off, since a face cached by family name would outlive the
   fonts it came from. Without the call nothing changes. `measure_text_width`
   is exported so that Graphviz labels (`core/src/graphviz.rs`) are measured
   the same way.

3. **Labeled flowchart edges go straight to their target, with the label
   beside them** (`src/layout/flowchart/route_labels.rs`,
   `provisional_route_label_center`; `src/layout/label_placement.rs`,
   `flowchart_pose_center_target` and `flowchart_center_label_candidates`).

   Before routing, the crate reserves a box for each long or wide edge label,
   and that box is an obstacle for the labeled edge itself: the router keeps
   the edge out of it, and a later pass detours the finished path round it.
   When the edge's two ports face each other (parent bottom to child top in a
   top-down chart), the box was centred on the straight route between them
   whenever it fit in the rank gap. So every such edge went round its own
   label: out along the parent's border, far to the side, and into the child
   from the side. Now the box sits beside that route, one margin out from
   whichever port is further out on that side. Back edges and loops (ports on
   the same side) and L-shaped edges keep the original placement.

   The final label position is chosen later, and two things there put labels
   for near-vertical edges across their own edge: the distance the cost aims
   for between label centre and edge counted only 0.45 of the label's extra
   width, so on the tree "across the edge" cost about 100 and "just clear of
   it" several thousand; and the candidate offsets, which grow in steps of the
   label's width, had nothing between "across the edge" and about 50 px away.
   A last pass then pushed such labels a fixed step off, onto nodes and other
   edges. Now the target counts the full width, and labels beside
   near-vertical segments also get the same just-clear candidates the first
   placement pass uses. Labels beside horizontal segments are unchanged.

   Measured on the labeled binary tree in `core/tests/mermaid_layout.rs`
   (same nodes): edge length 2074 to 834, 60% shorter; edges with a detour
   6 to 0; every edge now leaves the parent's bottom and enters the child's
   top, and each label sits within 24 px of its own edge, clear of other
   edges and nodes. Across 35 flowcharts (upstream's fixtures and comparison
   sources plus a few labeled ones), 19 changed and 16 came out
   byte-identical (among them left-to-right charts whose labeled edges are
   straight, such as `flowchart_labels`). Summed over all 35: edge length
   47390 to 41917, and no chart got longer; edges with a detour 30 to 8;
   labels touching a node 10 to 4; labels overlapping each other 2 to 0.
   Labels lying on another edge went 3 to 5: these are crowded spots with no
   clear place (a label on a neighbour's edge in a three-way fan-out, a
   label crossed by an edge that no longer detours in
   `flowchart_cross_subgraph_labels`, one more in `flowchart_opaque`).

4. **A quoted edge label is drawn without its quotes** (`src/parser.rs`,
   `parse_edge_line`, which now wraps the original as `parse_edge_line_raw`).

   mermaid.js reads `-->|"left: 70 visits"|` as one quoted string and draws
   `left: 70 visits`; the crate kept and drew the quotes. Now a label that is
   exactly one double-quoted string loses them; quotes inside a label
   (`|say "hi" now|`) stay, and `|""|` gives no label. Tested in
   `core/tests/mermaid_layout.rs`.

When a release fixes these, delete this folder and the `[patch.crates-io]`
section.
