# Third-party notices

Visual Notepad's own code is under the MIT license (see `LICENSE`). It is
built on the components below. Binary packages also contain the license
texts of every bundled library in their `licenses/` folder.

## Linked libraries

| Component | License | Source |
|---|---|---|
| Qt 6 (Core, Gui, Widgets, Svg, PrintSupport, platform and print plugins) | LGPL-3.0-only | <https://code.qt.io/cgit/qt/>; the packages use conda-forge's `qt6-main` build |
| KDE KSyntaxHighlighting 6.31 | MIT (library code); syntax definition files carry their own licenses (see below) | <https://invent.kde.org/frameworks/syntax-highlighting/-/tree/v6.31.0> |
| MicroTeX (math rendering) | MIT | <https://github.com/NanoMichael/MicroTeX/tree/0e3707f6dafebb121d98b53c64364d16fefe481d> |
| TinyXML-2 10.0.0 | Zlib | <https://github.com/leethomason/tinyxml2/tree/10.0.0> |
| ICU | Unicode-3.0 | <https://github.com/unicode-org/icu> |
| Rust crates in `core/` (comrak, merman, RaTeX, mermaid-rs-renderer, layout-rs, resvg, cxx and their dependencies) | MIT, Apache-2.0, BSD-2/3-Clause, Zlib, Unicode-3.0, Unicode-DFS-2016, Unlicense (each crate's own choice); MPL-2.0 for the three below. Every crate built into the app is listed, with its version, license and the license texts it ships, in `licenses/rust/README.md` (in the source: `resources/licenses/rust/`, written by `scripts/rust_licenses.py`) | `core/Cargo.lock` lists the exact versions |
| merman 0.12.3 (Mermaid diagrams; its `merman-*`, `dugong`, `manatee` and `roughr-merman` crates) | MIT OR Apache-2.0, except `merman-unicode-linebreak` (Apache-2.0 only) and `roughr-merman` (MIT); they carry code from Mermaid, Dagre, Cytoscape.js, D3 (d3-sankey and fmin are BSD-3-Clause, other D3 parts ISC), DOMPurify and others, listed with their licenses in `licenses/merman/README.md` (in the source: `resources/licenses/merman/`), with each license text | <https://github.com/Latias94/merman/tree/v0.12.3> |
| hypher 0.1.8 (where English words may be divided, for justified text) | MIT OR Apache-2.0 (`licenses/rust/hypher-0.1.8/`) | <https://github.com/typst/hypher/tree/v0.1.8> |
| Hyphenation patterns for American English (`hyph-en-us.tex` of the hyph-utf8 package, built into the executable by hypher); copyright 1990, 2004, 2005 Gerard D.C. Kuiken | The file's own permissive license: copying, distribution and modification without royalty, with its notice kept (`licenses/hyphenation/hyph-en-us-NOTICE.txt`) | <https://github.com/typst/hypher/blob/main/patterns/hyph-en-us.tex> |
| RaTeX 0.1.16 (formulas in Mermaid diagrams, through merman, and formulas copied for Word; its `ratex-*` crates) | MIT (`licenses/ratex/LICENSE`; in the source: `resources/licenses/ratex/`) | <https://github.com/erweixin/RaTeX/tree/v0.1.16> |
| KaTeX fonts (20 faces, built into the executable unmodified by RaTeX for formulas) | SIL Open Font License 1.1; copyright Design Science, Inc. and Khan Academy (`licenses/ratex/KaTeX-fonts-NOTICE.txt`, `KaTeX-fonts-OFL.txt`) | <https://github.com/KaTeX/KaTeX> |
| cssparser 0.38.0, cssparser-macros 0.7.1, dtoa-short 0.3.5 (used by merman), unmodified | MPL-2.0; their source is at the links | <https://github.com/servo/rust-cssparser>, <https://github.com/upsuper/dtoa-short>; also on crates.io |
| mermaid-rs-renderer 0.3.1, a modified copy in `core/vendor/mermaid-rs-renderer` | MIT (`core/vendor/mermaid-rs-renderer/LICENSE`); the changes are listed in the README there | <https://github.com/1jehuang/mermaid-rs-renderer/tree/v0.3.1> |
| merman-render-core 0.12.3 (part of merman, above), a modified copy in `core/vendor/merman-render-core` | MIT OR Apache-2.0 (`core/vendor/merman-render-core/LICENSE-MIT`, `LICENSE-APACHE`); the changes are listed in the README there | <https://github.com/Latias94/merman/tree/v0.12.3> |

Qt is linked dynamically. You may replace the bundled Qt libraries with your
own build of the same version; the source for the version in a package is
available from the link above, or from the author on request.

## KSyntaxHighlighting syntax definitions

KSyntaxHighlighting compiles its syntax definition files into its library.
Most are MIT; some are under the LGPL or GPL. Each file states its license
in its header.
The complete source of the library, including every definition, is at the
link above.

## Fonts

Markdown and diagram text is in **Selawik** 1.01, which the app embeds:
Microsoft's open-source stand-in for Segoe UI, which may not be
redistributed. Interface text uses the system's font, with Segoe UI or
otherwise Selawik behind it. Selawik is under the SIL Open Font
License 1.1 (`resources/fonts/Selawik-OFL.txt`); source:
<https://github.com/microsoft/Selawik/releases/tag/1.01>.

Code is in **Inconsolata** (SemiExpanded Regular and Bold), which the app
embeds: it was modelled on Consolas, which may not be redistributed, and has
the same character width. Inconsolata is under the SIL Open Font License
1.1 (`resources/fonts/Inconsolata-OFL.txt`); source:
<https://github.com/google/fonts/tree/main/ofl/inconsolata>. The two files
are changed in one thing, by `scripts/whole_backticks.py`: backticks that
stand together keep their shape.

Algorithms (pseudocode) are in **Latin Modern** 2.004 (Roman 10 Regular,
Bold, Italic and Bold Italic, and Mono 10 Regular): the font LaTeX sets
papers in, Computer Modern, with more characters. Copyright 2003, 2009
B. Jackowski and J. M. Nowacki (on behalf of TeX users groups). It is under
the GUST Font License (`resources/fonts/LatinModern-GUST-FONT-LICENSE.txt`),
a form of the LaTeX Project Public License 1.3c
(`resources/fonts/LatinModern-LPPL-1.3c.txt`). The app embeds five of the
font family's files, unchanged; the complete, unmodified family is at
<https://ctan.org/pkg/lm>.

## MicroTeX resources

The math fonts shipped under `microtex/res/fonts` are under the SIL Open Font
License, Knuth's license for the Computer Modern fonts, and the dsrom font
license; their texts are in `microtex/res/fonts/licences`. MicroTeX's
`res/greek` and `res/cyrillic` packages are GPL-3.0 and are **not** included.

## Bundled system libraries (packages only)

The Linux and Windows packages bundle the libraries the app needs at run time
(for example FreeType, HarfBuzz, fontconfig, libpng, zlib, libjpeg-turbo,
PCRE2, GLib, libxkbcommon). Their licenses (FreeType License, MIT, zlib, IJG,
BSD, LGPL-2.1-or-later and others) are included with each package.

For printing, the Linux package also bundles the CUPS client library libcups
(Apache-2.0, <https://github.com/OpenPrinting/cups>) and the libraries it
uses, MIT Kerberos (MIT) and keyutils (LGPL-2.1-or-later). On macOS and
Windows printing uses the system's own print services.
