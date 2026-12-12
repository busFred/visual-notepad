# merman-render-core 0.12.3 (vendored, patched)

A copy of merman-render-core 0.12.3 from crates.io
(<https://github.com/Latias94/merman>, MIT OR Apache-2.0: see `LICENSE-MIT`,
`LICENSE-APACHE`, and the crate's own third-party notices in
`THIRD_PARTY_NOTICES.md` and `THIRD_PARTY_LICENSES/`), used instead of the
crates.io release through `[patch.crates-io]` in `core/Cargo.toml`. The rest
of merman (0.12.3, pinned) comes from crates.io as before.

Delete this copy, and its `[patch.crates-io]` line, when upstream fixes the
changes below; until then, keep it at the version the other merman crates
are pinned to.

## What is here

The crate as published: `src/`, `assets/`, `tests/`, the normalized
`Cargo.toml` and the licence and notice files. The crate's own README is
`README.upstream.md`. Left out: the registry's `Cargo.lock`,
`Cargo.toml.orig` and checksum files.

## What was changed, and why

Each change is marked `Visual Notepad:` in the source.

1. **Text beside a formula keeps the space between them**
   (`src/math/prepared.rs`, `prepare_compiled_ratex_mixed_html_label`;
   `Line::append_space` in `src/math/prepared/mixed_projection.rs`).

   In a label that mixes text and a formula, such as
   `A["Area $$\pi r^2$$ of a circle"]`, each piece of text is measured and
   drawn trimmed, so the label read "Areaπr²of a circle". Mermaid sets such a
   line in a `display: flex` row (`renderKatexUnsanitized` in
   `packages/mermaid/src/diagrams/common/common.ts`), where each run of text
   is a flex item whose end spaces the browser drops, and merman copies that
   on purpose. Here one space's width (of the label's font) is put back
   wherever the source has white space between a piece of text and the
   formula beside it, in the drawing and in the label's size, as inline text
   would have it. White space alone between two formulas is one space: such
   a line (`$$a$$ $$b$$`) counts as mixed, not as formulas only
   (`ratex_formula_row_has_only_formulas` in `src/math.rs`), so it is laid out
   this way; `$$a$$$$b$$` stays formulas only, with no space. The browser
   HTML (merman's other outputs) is left as it was.

2. **An edge label with a formula keeps its box**
   (`src/math/projection.rs`, `project_prepared_math_with_checkpoints`).

   A flowchart edge label is a `foreignObject` holding
   `<div class="labelBkg"><span class="edgeLabel">…</span></div>`, whose
   background (`.edgeLabel`, the theme's `edgeLabelBackground`) is the box
   the edge line stops at; the foreignObject fallback draws it as a
   `<rect>`. For a label with a formula, the projection put the formula's
   `<use>` in place of the whole `foreignObject`, box and all, so the edge
   ran through the formula. In Mermaid the formula sits inside that span and
   has the box like any label. Here the `foreignObject` of a label with a
   `labelBkg` inside an edge label (`g.edgeLabel`: an icon or picture
   node's label has the same markup, and no box) stays, its formula replaced
   by a zero-width space (text, so
   the fallback resolves the box's colour exactly as for a plain label, and
   draws nothing), and the formula's `<use>` follows it, drawn over the box.
