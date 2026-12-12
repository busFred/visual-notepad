# RaTeX and the KaTeX fonts

Formulas in Mermaid diagrams (`$$…$$`) are drawn by RaTeX
(<https://github.com/erweixin/RaTeX>), through merman, built into the
executable from these crates (versions as in `core/Cargo.lock`):

| Crate | Version | License |
|---|---|---|
| ratex-font | 0.1.16 | MIT (`LICENSE`) |
| ratex-font-loader | 0.1.16 | MIT (`LICENSE`) |
| ratex-katex-fonts | 0.1.16 | MIT (`LICENSE`); the fonts it embeds: SIL OFL 1.1, below |
| ratex-layout | 0.1.16 | MIT (`LICENSE`) |
| ratex-lexer | 0.1.16 | MIT (`LICENSE`) |
| ratex-parser | 0.1.16 | MIT (`LICENSE`) |
| ratex-svg | 0.1.16 | MIT (`LICENSE`) |
| ratex-types | 0.1.16 | MIT (`LICENSE`) |
| ratex-unicode-font | 0.1.16 | MIT (`LICENSE`) |

The crates carry no license file; `LICENSE` is RaTeX's own, from the
repository at the tag `v0.1.16`.

The KaTeX fonts, built into the executable unmodified (KaTeX_AMS-Regular,
KaTeX_Caligraphic-Bold and -Regular, KaTeX_Fraktur-Bold and -Regular,
KaTeX_Main-Bold, -BoldItalic, -Italic and -Regular, KaTeX_Math-BoldItalic and
-Italic, KaTeX_SansSerif-Bold, -Italic and -Regular, KaTeX_Script-Regular,
KaTeX_Size1 to KaTeX_Size4-Regular, KaTeX_Typewriter-Regular), are from the
KaTeX project (<https://github.com/KaTeX/KaTeX>), under the SIL Open Font
License 1.1:

- `KaTeX-fonts-NOTICE.txt`: copyright holders and Reserved Font Names
  (RaTeX's `licenses/KaTeX-fonts-NOTICE.txt` at `v0.1.16`);
- `KaTeX-fonts-OFL.txt`: the license, as the crate ships it
  (`ratex-katex-fonts` `fonts/OFL.txt`);
- `KaTeX-fonts-FONT_NOTICE.txt`: the crate's own note on them
  (`fonts/FONT_NOTICE.txt`).

When RaTeX is updated, copy these again and update the table
(`core/tests/notices.rs` checks the crate versions).
