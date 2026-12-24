# Comrak 0.59.0

This is the library from the comrak 0.59.0 crate (BSD-2-Clause, see COPYING).
The app uses it without default features. The command line program, examples,
benchmarks and upstream test suite are omitted.

Visual Notepad needs the definitions Comrak removes during block parsing,
including duplicates inside containers, and every reference lookup during
inline parsing. The public broken-link callback only sees failed lookups.
The changes in src/lib.rs, src/parser/mod.rs and src/parser/inlines.rs add
parse_document_with_references. It records those events and optionally
supplies the full document's definitions and remaining expansion budget
when parsing a slice. The regular parser still resolves references normally.

The option extension.latex_algorithms (src/parser/options.rs, src/parser/mod.rs
and src/nodes.rs) reads a LaTeX algorithm written without a code fence as one
raw block.

When updating, check the expansion limit in finalize_document and RefMap
against the replay in core/src/render/incremental/references.rs. Run the
reference differential tests, including the ignored long run.
