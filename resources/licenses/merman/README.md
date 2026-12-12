# merman and the code it carries

The app draws Mermaid diagrams with merman (<https://github.com/Latias94/merman>),
built into the executable from these crates (versions as in `core/Cargo.lock`):

| Crate | Version | License (as used here) |
|---|---|---|
| merman | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-core | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-core-flow | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-core-graph | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-core-preprocess | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-core-sequence | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-core-structured | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-markup | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-model | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render-charts | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render-core | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render-flow | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render-graph | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render-sequence | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-render-structured | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-theme-contract | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| merman-unicode-linebreak | 0.12.3 | Apache-2.0 only (`LICENSE-APACHE`) |
| dugong | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| dugong-graphlib | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| manatee | 0.12.3 | MIT (`LICENSE-MIT`), or Apache-2.0 |
| roughr-merman | 0.12.8 | MIT (`roughr-merman-LICENSE`) |

These crates translate, copy or embed code from the projects below. Their
license texts, as the crates ship them (each crate's `THIRD_PARTY_LICENSES`
folder; details in its `THIRD_PARTY_NOTICES.md`), are in `third-party/`.

| Project | Version | License | Source | Text | In crates |
|---|---|---|---|---|---|
| Mermaid | 12.4.1 | MIT | <https://github.com/mermaid-js/mermaid> | `third-party/mermaid/LICENSE` | merman-core, -core-flow, -core-graph, -core-preprocess, -core-sequence, -core-structured, -markup, -model, -render, -render-charts, -render-core, -render-flow, -render-graph, -render-sequence, -render-structured |
| Dagre | 2.0.2 | MIT | <https://github.com/dagrejs/dagre> | `third-party/dagre/LICENSE` | dugong |
| Graphlib | 2.2.4 | MIT | <https://github.com/dagrejs/graphlib> | `third-party/graphlib/LICENSE` | dugong-graphlib |
| Cytoscape.js | 3.34.4 | MIT | <https://github.com/cytoscape/cytoscape.js> | `third-party/cytoscape/LICENSE` | manatee, merman-render-graph |
| cytoscape.js-cose-bilkent | 4.1.0 | MIT | <https://github.com/iVis-at-Bilkent/cytoscape.js-cose-bilkent> | `third-party/cytoscape-cose-bilkent/LICENSE` | manatee |
| cytoscape.js-fcose | 2.2.0 | MIT | <https://github.com/iVis-at-Bilkent/cytoscape.js-fcose> | `third-party/cytoscape-fcose/LICENSE` | manatee, merman-render-graph |
| cose-base 1.x | 1.0.3 | MIT | <https://github.com/iVis-at-Bilkent/cose-base> | `third-party/cose-base-v1/LICENSE` | manatee |
| cose-base 2.x | 2.2.0 | MIT | <https://github.com/iVis-at-Bilkent/cose-base> | `third-party/cose-base-v2/LICENSE` | manatee |
| layout-base 1.x | 1.0.2 | MIT | <https://github.com/iVis-at-Bilkent/layout-base> | `third-party/layout-base-v1/LICENSE` | manatee |
| layout-base 2.x | 2.0.1 | MIT | <https://github.com/iVis-at-Bilkent/layout-base> | `third-party/layout-base-v2/LICENSE` | manatee |
| non-layered-tidy-tree-layout | 2.0.2 | MIT | <https://github.com/stetrevor/non-layered-tidy-tree-layout> | `third-party/non-layered-tidy-tree-layout/LICENSE` | merman-render-graph |
| d3-hierarchy | 3.1.2 | ISC | <https://github.com/d3/d3-hierarchy> | `third-party/d3-hierarchy/LICENSE` | merman-render-charts |
| d3-path | 3.1.1 | ISC | <https://github.com/d3/d3-path> | `third-party/d3-path/LICENSE` | merman-render, -render-charts |
| d3-shape | 3.2.0 | ISC | <https://github.com/d3/d3-shape> | `third-party/d3-shape/LICENSE` | merman-render, -render-charts |
| d3-sankey | 0.12.3 | BSD-3-Clause | <https://github.com/d3/d3-sankey> | `third-party/d3-sankey/LICENSE` | merman-render-charts |
| fmin | 0.0.4 | BSD-3-Clause | <https://github.com/benfred/fmin> | `third-party/fmin/LICENSE` | merman-render-charts |
| @upsetjs/venn.js | 2.0.0 | MIT | <https://github.com/upsetjs/venn.js> | `third-party/venn-js/LICENSE` | merman-render, -render-charts |
| Rough.js | 4.6.6 | MIT | <https://github.com/pshihn/rough> | `third-party/roughjs/LICENSE` | merman-render |
| rough-rs (roughr) | 0.12.0 | MIT | <https://github.com/orhanbalci/rough-rs> | `third-party/rough-rs/LICENSE` | merman-render |
| ZenUML Core | 3.50.1 | MIT | <https://github.com/mermaid-js/zenuml-core> | `third-party/zenuml-core/LICENSE` | merman-core-sequence, -render-sequence |
| DOMPurify | 3.5.1 | Apache-2.0 or MPL-2.0 | <https://github.com/cure53/DOMPurify> | `third-party/dompurify/LICENSE` | merman-core, -markup |
| sanitize-url | 7.1.2 | MIT | <https://github.com/braintree/sanitize-url> | `third-party/sanitize-url/LICENSE` | merman-core, -markup |
| ego-tree code in roxmltree | roxmltree 0.21.2 | ISC | <https://github.com/RazrFalcon/roxmltree> | `third-party/roxmltree-ego-tree/LICENSE-ISC` | merman-render, -render-core, -render-graph |
| unicode-linebreak | 0.1.5 | Apache-2.0 | <https://github.com/axelf4/unicode-linebreak> | `third-party/unicode-linebreak/LICENSE` | merman-render, -render-core, -unicode-linebreak |

When merman is updated, copy the texts again from the new crates and update
both tables (`core/tests/notices.rs` checks the crate versions).
