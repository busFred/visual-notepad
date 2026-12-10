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

When a release fixes these, delete this folder and the `[patch.crates-io]`
section.
