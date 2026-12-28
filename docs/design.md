# Visual Notepad design

Visual Notepad (`visnotepad`) is a native, lightweight replacement for
Notepad with first-class Markdown editing and preview. It replaces
VisualMarkdown, a trimmed VS Code/Electron fork, and must reach parity with
that app's Markdown editing and preview features.

Targets: Windows and Linux (Linux Mint 22.3 is the reference desktop), on
x86-64 and ARM64, and macOS 11 or later on Intel and Apple Silicon. The app
should look and behave the same on every system.

## Scope

In:

- Markdown: source mode, side-by-side source/visual, and a hybrid visual
  editor; outline; GFM, math, front matter, Mermaid, Graphviz, pseudocode;
  links; formatting.
- Diagram files (Mermaid, Graphviz): the same modes, showing the diagram.
- Any other text file, xed-style: syntax highlighting only.
- Multiple cursors, VS Code-style find/replace, customizable shortcuts.

Out: extensions/VSIX, theme installation, command palette, language
servers, completion, diagnostics and other IDE features.

## Stack

| Part | Choice | Notes |
|---|---|---|
| UI | Qt 6 Widgets (C++20), Fusion style | Qt shipped as shared libraries (LGPLv3) |
| Highlighting | KSyntaxHighlighting (KDE Frameworks 6) | Code blocks and text files |
| Markdown parsing | comrak, in the Rust `vn-core` crate | GFM, math, front matter, source positions |
| Mermaid | merman (Rust) with Mermaid's own Dagre layout, the look of Mermaid 11 (`core/src/merman_svg.rs`); usvg turns its SVG into shapes (text as outlines) that Qt draws. The earlier renderer, mermaid-rs-renderer (a patched copy in `core/vendor/`), stays for a release as a fallback: hidden setting `markdown/mermaidRenderer` = `legacy`, read at start | Dagre everywhere (Mermaid 12 defaults to ELK); Mermaid 11's label wrapping (200 px, no minimum box width). Text size: see below |
| Graphviz (DOT) | layout-rs (Rust) parses and lays out; drawn as SVG in Mermaid's modern look, then the same shapes as Mermaid | Fences `dot` and `graphviz`. Text size: see below |
| Math | MicroTeX, Qt backend, in a worker process (`visnotepad --math-worker`): it is not safe on formulas from strangers. The worker sends each formula back as shapes (glyph outlines, rules), checked by the app and drawn at any zoom on the text's baseline | User macros via `\newcommand` |
| Formatter | comrak | Edit > Format Document |
| C++/Rust glue | cxx, built by Corrosion | `src/` includes `vn_core_bridge/lib.h` |

The hybrid editor is a port of `@vscode/markdown-editor` 0.0.2-119 (MIT),
whose TypeScript was recovered from the npm package's source maps. The
parser, commands, model and diff logic port directly; the browser view is
rewritten for Qt. The model is extended from one selection to a list of
selections for multiple cursors. One editor core serves Markdown and plain
text. Find/replace (replace, replace all, preserve case, history) follows
VS Code's `editor/contrib/find`. Ported Microsoft code keeps its MIT notice.

## Look

Theme "Light Grey Warm" is the only theme and is not exposed in settings.
Colours derive from the Windows 2000 grey `#D4D0C8`; surfaces are flat, with
no bevels. Values live in `src/Theme.h`.

| Surface | Colour |
|---|---|
| Editor, text inputs | `#EFEEEB` |
| Active block | `#F6F5F3` |
| Menu bar, menus, dropdowns, Preferences pane | `#E9E7E2` |
| Code block | `#E4E2DD` |
| Side bar, inactive tab | `#DDDAD4` |
| Status bar, tab strip | `#D4D0C8` |
| Panel title | `#CBC7BD` |
| Dividers | `#BAB5AB` |
| Muted text | `#7C766A` |
| Accent (navy) | `#0A246A` |
| Selection, menu hover | `#CFD5E3` with navy text |
| Switch on | `#6F82AD` |

### Fonts

Documents look and paginate the same on Windows, Linux and macOS, so the
fonts they are drawn in are bundled with the app, not taken from the system:

| Text | Default font | Size | Set in |
|---|---|---|---|
| Markdown text (Visual view, Read mode, print and PDF), printed headers and footers | Selawik | 10.35 pt (headers: their own size) | `theme::defaultTextFont()` |
| Code (source editor, code blocks, print) | Inconsolata SemiExpanded | 9 pt | `theme::defaultEditorFont()` |
| Diagram text (Mermaid and Graphviz), drawn and measured | Selawik | the diagram's | `core/src/mermaid.rs` (`fonts()`, `with_bundled_font`) |
| Algorithms (pseudocode) | Latin Modern Roman and Mono | the text's | `theme::algorithmFont()` |
| Menus, dialogs and other interface text | the system's UI font | the system's | `setUiFont` in `src/Theme.cpp` |

- Why bundled: a system font differs from system to system (Segoe UI on
  Windows, the desktop's font on Linux, San Francisco on macOS), so the same
  document broke its lines and pages differently on each, and tests that
  passed on one machine failed on another. Segoe UI and Consolas, the fonts
  the design was drawn with, may not be redistributed; Selawik and
  Inconsolata (both SIL Open Font License, see `THIRD-PARTY-NOTICES.md`) are
  their open look-alikes with nearly the same widths.
- The sizes are fixed, not derived from the system's UI font: they are what
  Windows gave before (its UI font, Segoe UI 9 pt at 96 dpi, 15% larger for
  text; Qt's Windows theme takes the fixed-pitch font at the UI font's size).
- On screen, documents have the same pixels everywhere: Qt's macOS screens
  take a point as a pixel (72 dpi), so there the document views (source,
  Visual view, Read mode, and the item tabs made from them) draw a point
  96/72 times larger, as large as Windows and Linux at 96 dpi
  (`theme::screenPointScale`, used where the tab sets the views' zoomed font
  and for the diagram text size setting). Sizes stay in points in
  Preferences, the zoom percentage and printing; menus and dialogs are not
  scaled. `tests/test_screen_points.cpp` runs on a 96 dpi screen and on an
  offscreen one set up as macOS's (`tests/offscreen-72dpi.json`).
- Document text hints only up and down (`PreferVerticalHinting`), so
  characters keep their design widths: full hinting (Qt's FreeType default
  on Windows, some Linux setups, DirectWrite at 100%) rounds each width to
  whole pixels and lines break at other words. Printing (no hinting) and
  diagrams (measured from the font file) use design widths too.
- The bundled Inconsolata is asked for at the width the font database
  read its SemiExpanded cut as (tried once: fontconfig 113, DirectWrite
  and FreeType 112, Core Text 125 or 100), so that another Inconsolata the
  user installed does not replace it and Qt does not stretch the glyphs.
  A Selawik the user installed is the same design and may be used instead
  of the bundled one; only a different version's widths would differ.
- The bundled Inconsolata is changed in one thing, by
  `scripts/whole_backticks.py`: backticks that stand together keep their
  shape (as it comes, the font takes one beside another for an accent over a
  capital, flat and higher, and code fences look cut off at the top). Not by
  turning the font feature off (`ccmp`), which would also split the emoji of
  the fonts behind it.
- Lines of code blocks (Visual view, Read mode, print) are as far apart as
  the source editor's: Preferences > Editor > Line spacing times the code
  font's size, never closer than the font asks for.
- Preferences > Markdown > Text font and Preferences > Editor > Font still
  override family and size; their reset goes back to the bundled font.
- Both bundled fonts cover Latin-script languages only. Greek, Cyrillic, CJK,
  emoji and other scripts fall back to the system's fonts: for Markdown text
  through the UI font's families placed after Selawik, for code through the
  system's fixed-pitch font, for diagrams through the rest of the theme's
  family list and usvg's search of the system fonts, which are loaded
  behind the bundled ones. Such text can still differ between systems.
- Interface text keeps the system's font so the app looks native; where its
  font lacks a script, Segoe UI and then Selawik stand behind it.
- The fonts are registered once: with Qt on first use (`addBundledFonts`),
  and in the diagram font database, which diagram text is measured with
  (`core/src/text_width.rs`: in the face usvg will draw it with, by weight).

## Layout

- VS Code layout under the native OS title bar. Dialogs are separate OS
  windows with OS title bars. On Cinnamon's Wayland session that takes
  XWayland, which the app picks by itself there (`needsXWaylandTitleBar`):
  Cinnamon's window manager gives Wayland windows no title bar.
  `QT_QPA_PLATFORM=wayland` overrides it.
- Menu bar (File, Edit, Selection, View, Help) inside the window on every
  desktop; no command palette.
- Outline: left panel, Markdown only, toggled by View > Outline or Ctrl+Shift+B;
  hidden for other files.
- Tab strip, right end: Split Editor (opens an empty right group).
- Markdown modes: four icon buttons in the status bar, left of Scroll |
  Columns, for the active group's tab: Source, Source / Visual, Visual
  Editor, View Only (the Visual Editor, read-only). The View menu has the
  same four. Beside the source the visual half is always a read-only
  preview. The default mode is a setting. Scroll | Columns changes only the
  layout: Source and the Visual Editor edit in both, View Only is read-only
  in both, and Source / Visual has no columns (the switch is greyed).
- Find bar: VS Code style, docked top-right of the editor.
- Tabs can be dragged out into a new window; also a tab menu item
  "Move to New Window" (Ctrl+K O).
- A picture, diagram, table or equation opened on its own (a click in View
  Only, Ctrl+click when editing, read mode's Open and picture chips) shows
  in a tab beside its document (`ItemTab`): in the group to the right of
  the document's, or a new one split off to the right; the document keeps
  the focus. The tab, "Diagram – notes.md" and the like, holds the zoom
  viewer (Fit, −, slider, +, 1:1, per cent; ‹ › for a set of pictures, each
  read from its file when it is shown, and only that one held).
  Opening the same item again brings its tab (or window) forward. Its menu:
  Close, Close Others, Close to the Right, Close All | Show in Document
  (selects its lines), Copy Image | Split Up/Down/Left/Right (moving it) |
  Move to New Window, an ordinary window of no parent (it can go behind the
  main window). It can be dragged like a document tab (alone, never
  copied). It closes with its document tab, follows edits of its block
  (once parsed) and, when the block is deleted, keeps the last picture with
  a note. Item tabs are not part of the session. While one is current, the
  document commands (Save, Find, Go to Line, modes, formatting) are off.
- Status bar, Notepad-style right-aligned columns: position, selections,
  zoom, line ending, encoding, language (clickable), sizing grip. In a window
  too narrow for all, whole columns hide (indentation, line ending, encoding,
  language, then the position) and a "…" column lists them. Zoom is
  per tab and, in Source / Visual, per half: the half last clicked has a 2 px
  accent line, and the keys, Ctrl+wheel and the cell's popup act on it.
  The Columns button opens a popup with the shown count above the width
  slider. Both rows have − and + buttons. The per-tab count and width start
  from the preferences. "As many as fit" picks the count once, at the first
  layout, using the preferred width. Columns narrow in steps of five
  characters down to 40 to fit the count; if fewer fit even at 40, fewer
  show. The slider ends at the widest setting that fits the shown count.
  Adding or removing columns, resizing, and zooming preserve the requested
  width. The slider and its − and + buttons change it. The session keeps all
  of this for every tab, with Scroll or Columns and the choice below (`Session.cpp`,
  "readLayout", "readColumns", "readChars", "caretMove", "readLayoutName"); a
  tab of an older session starts as a new one does.
  Under them (not in View Only, where nothing is typed) is "When typing passes
  the last column", for this tab, starting from Preferences > Markdown > Read
  mode: "Move on by one column" (the default), "Flow line by line" (by as few
  lines as show the caret) or "Turn the page" (to the page that starts with
  the caret's line). The same, mirrored, goes for the caret before the first
  column; a caret put far away (more than a column off the screen) always
  brings the page that starts with its line. The three choices are its buttons
  with a menu's check mark at the one in use. Plain-text files have it too.
  In View Only the cells of the caret and the file (indentation, line ending,
  encoding) hide in columns; an editable view has them all.
  Preferences > Markdown > Read mode also has "Start in" (Scroll or Columns:
  where a tab opened in View Only starts; the default is Scroll) and
  "Characters per line in Scroll" ("Full window", the default, or 50 to 140):
  in View Only in Scroll the text column is that many characters of body text
  wide, centred like a web page, and follows the setting at once in open tabs.
  Columns, the Visual Editor and the preview beside the source ignore it.
- Web links always prompt: Open, Copy, Cancel.
- Remote images (http/https) never load unasked. A bar above the visual view
  lists the hosts and the number of images and offers Load images / Don't
  load, for the session and per document; Don't load is final until the file
  is reopened. Preferences > Markdown > Remote images can be set to Never
  load. The bar counts what Qt would actually request (entities, background
  attributes and CSS `url()` included). Downloads are limited (20 MiB,
  5 redirects, never https to http, 10 s stall timeout, 4 at a time, at
  most 200 distinct addresses a session, no cookies, a generic User-Agent
  without the version), run off the GUI thread (Qt's network thread, and a
  worker thread decodes each picture once) and are cached in memory only
  (64 MiB as downloaded, 32 MiB decoded). Like local pictures they shrink to
  the column, open in the zoom viewer and count toward the render cache; an
  SVG that names a file on another machine is refused, as a local one is.
- Remote images never come from this machine or a local network: loopback
  (127/8, ::1), private (10/8, 172.16/12, 192.168/16, fc00::/7), link-local
  (169.254/16, which holds cloud metadata services, fe80::/10), carrier-grade
  NAT (100.64/10), unspecified and 0/8, multicast, reserved and broadcast,
  documentation and benchmarking ranges, IPv6 site-local and anything outside
  2000::/3; IPv4 inside IPv6 (mapped, compatible, NAT64, 6to4) is judged by
  its IPv4 address, Teredo is refused. Odd IPv4 spellings (`2130706433`,
  `0x7f000001`, `0177.0.0.1`, `127.1`) are read the way resolvers read
  them. Names `localhost`, `*.localhost`, `*.localdomain`, `*.local`,
  `*.internal`, `*.lan`, `*.home.arpa` and single-label names are refused
  without a lookup. Every other host, the first and each redirect's, is
  looked up before the request and refused if any of its addresses is not
  public; the request then goes to the address that was checked, with the
  name kept in the Host header and for TLS (SNI and the certificate check),
  over HTTP/1.1. Such pictures look like failed ones and the bar leaves them
  out; its tooltip says local-network pictures are never loaded.
  Remaining gaps: with a system proxy in use the proxy connects by name and
  looks it up itself, so a name that answers our lookup with a public address
  and the proxy's with a local one (DNS rebinding) reaches whatever the proxy
  can reach; and only one checked address is tried, so a host whose first
  address (IPv4 preferred) is unreachable fails rather than trying the next.
- Links that would run a program warn first (Open Anyway / Don't Open,
  default Don't Open, full path shown, never remembered): local files the OS
  would launch (`md::isLaunchable`: a deny-list of program, script,
  installer and shortcut suffixes, judged as Windows reads names, plus
  execute-bit files that are not plain documents) and every scheme other
  than http, https, mailto and file. Text files (scripts too) open in the
  app; network paths (UNC, `file://host`) are refused outright.

### Justified text

Preferences > Markdown > Rendering > "Justify text" (`markdown/justifyText`)
gives paragraphs, list items and quotes in the Visual view two straight
edges: Off, In columns (the default: only where the view shows columns; the
preview beside the source scrolls) or Everywhere. It applies to open tabs at
once.

- A line is filled by dividing its last word with a hyphen, by letters 98 to
  102 % as wide as they are, and by its spaces, which take what is left. No
  space gets wider than twice a normal one or narrower than 0.8 of it; a
  line that cannot be filled within that ends short, as the last line of a
  paragraph does. At least two letters stand before a hyphen and three after
  it, and no three lines in a row end in one where there is another way.
- Two ways (`justify::Mode`). *Paragraph* weighs a whole paragraph at once
  (Knuth and Plass's total fit: the breaks with the least demerits, wide
  spaces and hyphens counting most) and lets hyphens, commas and full stops
  stand half their width past the edge. *Lines* fills one line after the
  other, so that no line above an edit changes (but the one just before it,
  which may take its first word). A view that cannot be edited uses
  Paragraph, one that can uses Lines for all of its text, so nothing moves
  when the caret enters or leaves a paragraph.
- Not justified: headings, tables, code, front matter, algorithms, captions,
  centred text, text with tabs or written from right to left, and a line
  that ends in a line break of its own. Inline code, links that show an
  address, formulas and pictures in a line are neither divided nor
  stretched.
- Words are divided where TeX's patterns for American English allow
  (`core/src/hyphenation.rs`, the hypher crate). Words with digits, capitals
  inside or letters other than a to z, and those joined by a hyphen, slash
  or dot, are left whole.
- The breaks are the app's own, from the width of each word in the plain
  layout: with the bundled fonts, whose widths are not hinted, lines end at
  the same words on every system. `JustifiedText` puts them into the
  rendered document as line separators (after a hyphen in a divided word)
  and sets each line's letter width and spacing as layout formats. Nothing
  else knows: `RenderedBlock` gives out and takes positions and text without
  them, so the file, the clipboard, find, the caret, links and the check of
  rendered edits see the text as it is.
- A caret between the two parts of a divided word is drawn at the start of
  the second line; End stops before the last letter of the first.
- Printing can use Paragraph (`MarkdownSource::Options::justifyText`): "Justified
  text" in the Print window (`PrintSettings::justifyText`), off at first and
  apart from the setting for the screen.

## Visual editor

The hybrid editor shows every block rendered and is typed into like a word
processor (`VisualView`, "Rendered editing").

- As in VS Code's preview, the space between two blocks is the blocks' own
  (`spacing::betweenBlocks`, 0.6 of the body line height), never the blank
  lines': none, one or several between two blocks look the same, and those
  before the first block or after the last show nothing. A blank line the
  caret or a selection is on opens as a line of source to type on, and
  closes again when the caret leaves. Printing "As shown in Visual" spaces
  blocks the same way.
- Tables, pictures, diagrams, equations and code boxes keep no room above
  them for the strip that shows while the pointer is on them (chevron,
  label, read mode's Open): it is drawn over the space above the block, its
  bottom on the block's top, and where that space is lower than the strip
  (it is, at 0.6 of a line) over the block's top edge too, on the view's
  background; never over the block above (over the first block, the view's
  top margin; in read mode, never above the column). So these blocks are
  spaced as paragraphs are. Pointing at the strip counts as pointing at its
  block. In a view that can edit, the band above a table's columns reaches
  over the strip and wins there, but for the strip's chevron.
- A click puts the caret where it lands in the rendered text; the block
  stays rendered. Links and task boxes act on the click. A double click
  opens the block as Markdown source, the caret at the clicked spot (in
  source a double click selects a word). The block closes again when the
  caret moves out of it, on Esc, or on a click in a side margin, on a blank
  line or below the end. Losing the focus shows it rendered meanwhile.
  Read-only views open nothing.
- Typing in rendered text goes into the source where the caret renders: at
  the edge of bold, italic, code, strikethrough or link text it takes the
  formatting of the character before the caret (at the start of a block or
  line, of the one after). `` * _ # ` [ ] < | \ ~ `` (and `$` with math on)
  are inserted escaped, as are `- + > =` and the dot or parenthesis of
  `1.` at the start of a line, so they show as typed. Text typed on a blank
  line becomes a paragraph of its own.
- Enter starts a new paragraph; in a list, a new item with the same marker
  (numbered on); in a quote, a new paragraph in it; in a heading, a
  paragraph after the heading. Backspace and Delete take one rendered
  character (with its escape) and remove markup they leave empty (`****`,
  `[](url)`); at the start of a list item (the end of one) they join it to
  the item before (after): its marker and box go. A selection in one block
  (mouse or Shift+arrows) is replaced or deleted the same way, and Format >
  Bold and the like wrap it. Arrows, Home and End move through the rendered
  text, from block to block over blank lines, without opening anything.
- Every edit is checked first: the block, parsed and rendered with it, must
  show what was typed (white space aside, typographic quotes and dashes as
  typed). What fails that, or cannot be done in rendered text (a selection
  over several blocks, joining two blocks, several carets, Ctrl+Backspace,
  Shift+Enter, Tab, an input method composing, typing in a table, code or
  front matter) opens the block as source and is done there. Math, diagrams,
  pictures and raw HTML take no typing until opened with a double click, as
  where it would go is unknown. A block over 2000 characters or 40 lines
  (a long list: an item) opens as source when typed into: it renders again
  at every keystroke, about 1 ms a KiB for a paragraph.
- A block edited in rendered text renders again at once from a parse of its
  own source (only that block; its link definitions and footnotes elsewhere
  show after the document's reparse, 120 ms after typing stops). Undo and
  redo work as in source, the caret drawn where it renders.
- A quote GitHub shows as an alert (`> [!NOTE]`, tip, important, warning or
  caution, alone on its first line, with something after it; the rules were
  checked against GitHub's own renderer) is a note box: the core leaves the
  line out and says the kind (`Block::note`), `RenderedBlock` draws the tint,
  the line at the left, the icon and the label around the text. The colours
  are the accent and four of the code highlighting's, made lighter or darker
  until they read on the tint (`theme::noteColor`). To the caret it is a
  quote: the label line belongs to no letter (`noteLead`), a double click
  shows it. Format > Note makes the lines, or the quote, one, or plain text
  again. Unlike on GitHub a note inside a foldable section is a box too. The
  formatter leaves the brackets of the line unescaped.
- Other quotes and footnotes are grey where that reads on the editor's
  colour, else in the muted text colour (`theme::documentGrey`).
- `<details>` with a `<summary>` is a foldable section: the summary, bold
  after a chevron, opens and closes it with a click or, the caret on it,
  Enter (a double click opens the block as source). The core cuts raw HTML
  at the section tags (`details.rs`), the app pairs them over the whole
  document (`folding::detailsSections`), so Markdown between blank lines,
  nested sections and headings all work. A closed one is a fold like that of
  a heading (`FoldKind::Details`), its row running on over the hidden ones:
  Collapse All and Expand All act on it, a caret in it opens it (find, the
  outline, links, go to line), and it is not saved, nor an edit. It starts as
  its `open` attribute says when first met (`VisualView::syncSections`);
  "Blocks start: Collapsed" does not touch it. Tags without a partner, or
  without a summary, and sections in a list or a quote show all they hold,
  as raw HTML. What is in an open section is moved in, a step for each
  section around it, four at most (`RenderContext::indent`,
  `VisualView::sectionIndent`): `RenderedBlock` lays the block out in the
  width that is left and shifts every place it takes and gives, so the view
  keeps counting from the column's edge. Source lines are not moved in, nor
  is anything on paper, where tables and pictures have places of their own.
  On paper all sections are open and the boxes have a line all around.
- In Columns all of this holds too (`VisualViewRead.cpp`). Every row is where
  `md::ReadFlow` puts it: a block opened as source breaks between any two of
  its lines, as code does; the caret, the cell box, the table toolbar and the
  figure bar are in the column that shows their part of the row. The text
  before the edited place stands still: the screen fills again from the same
  place of the text (`ReadAnchor`), whatever the edit did to the rows, until
  the caret goes past the last column. A picture leaves its column when the
  text needs its room, and stays in the next. Keys: the arrows, Home, End
  and typing are the caret's (Space types); Page Up and Page Down turn the page
  and the carets go along, as in the source view's columns, with Alt they
  stay; Ctrl+Up and Ctrl+Down move a line. A drag under the last column (over
  the first) moves on by a column. View Only keeps the reading keys (Space,
  Left and Right turn the page). A key costs what it costs in Scroll and the
  layout of the screen: rows off it are not measured.
- A long top-level list (16 items or 2 KB of HTML on) shows an item a row:
  each item renders on its own (`RenderedBlock::createItem`) and the view
  draws its bullet or number as Qt draws a list's (`drawListItem`), so
  typing in an item, Enter or a join renders that item alone and the items
  after are only renumbered; only the rows on screen are laid out. It looks
  as the whole list does (Qt's margins between items, the same heights and
  line positions; markers round to pixels from the item's top, within half
  a pixel of the whole list's), except that an empty item shows its marker
  on an empty line where Qt drops it. Edits since the last parse are kept
  as line ranges: the items they touch are parsed again on their own (and
  must stay items of the list: same bullet or delimiter and indentation),
  the others keep the parse's rendering, also after the reparse when their
  HTML is unchanged. A list shows whole if an item cannot render alone as
  it does in the list: raw HTML other than the core's tags or out of
  balance in an item, an item opening with a list or a code block of
  several lines, a table.
- What is shown can be copied as more than its source (`VisualViewCopy.cpp`),
  from the end of the context menu, by the mouse or its key (then for what
  the caret is in or beside), in every view, also locked. Ctrl+C on a
  selection copies the source, as ever.
  - A table: Copy as CSV, as HTML, as Picture (`TableText`). Cells are read
    from the rendered table: a formula as its LaTeX, a link as its text. CSV
    is RFC 4180, as `text/csv` and as text; the same table is beside it as
    plain HTML, as spreadsheets take that first and put it in cells, where
    commas alone would end in one column or in an import dialog. A cell that
    a spreadsheet would take for a formula (it starts with `=`, `+`, `-` or
    `@` and is no number) is marked as text in that HTML. In the CSV, which
    has no such mark, one that calls a function or asks another program or
    file for its value (`name(`, `|…!`, `sheet!`, `'file'#`) gets an
    apostrophe before it (and the mark in Copy as HTML): the document may be
    someone else's. All others stay as they are, such as `+1 (555) 123` or
    `--verbose (optional)`. A link goes
    along only to a web, mail, phone or file address. The picture is drawn
    from the shapes at twice the size or the screen's scale, whole, on the
    page's background; of a very large table it is less sharp (at most 32
    million pixels, 32000 a side), and none is made below the size on
    screen; the status bar says so.
  - A formula: Enlarge (the picture viewer, drawn as shapes), Copy LaTeX, and
    Copy for Word (MathML). `core/src/mathml.rs` writes the MathML from what
    the RaTeX parser reads, in the forms Microsoft documents for Word: no
    CSS, no `mspace`, aligned lines as one column with alignment marks. What
    has no such form (lines in a table, raised boxes, commutative diagrams)
    is an error, and the entry is greyed out with the reason. A `\tag` is
    left out, and the status bar says so. On the clipboard it is text and, on
    Windows, the `MathML` format as well.
  - Code: a Copy button (`CodeBar`) in the top right corner of the box, or
    of what shows of it in the view or the column, while the pointer is on
    it; over the box's top edge where it would cover code. It takes no
    focus and moves no caret. Copy Code in the menu does the same. Not on
    diagrams and algorithms that show as pictures, nor yet on code inside a
    list or a quote, which is part of that block.

## A file another program writes

A file without unsaved changes takes in what another program writes
(`TextFile`), at most twice a second, as an edit of what changed. In every
view, in Scroll and in Columns (`TextViewFollow.cpp`):

- If the last line of text was on the screen (blank lines may follow it) and
  the text went on from there, the view goes on to the new end: in Scroll no
  farther than it must, in Columns as typing past the last column would
  (`md::ReadFlow::showEnd`, the chosen `CaretMove`). It all happens before the
  next paint: the new lines are parsed (or, in a large document, rendered
  from a parse of their own) first.
- Anywhere else the reader's place stays. So it does once the caret was moved
  away from the end, even with the end in sight, until the view is scrolled or
  turned with the end on it or the caret goes to the end again; and while the
  mouse selects, the scroll bar is held or a table's cell is open.
- A file written again as a whole counts if the old text, up to its last line,
  is still how it starts. A revert the user asks for does not move the view.
- The caret, selection and folds are those of any reload.
- In Source / Visual a half that did not show the end stays level with the one
  that did. A tab behind another goes to the end when it is shown.

### Pictures that stand together

Two or more pictures with nothing but white space between them (in one
paragraph, on lines of their own, or in paragraphs one after the other) are a
group and share the space. `figures::pictureGroups` says which, from the
parsed blocks alone, so that printing can ask it too. Not in a group: a
picture with words beside it, diagrams, formulas, tables, pictures in lists,
quotes, note boxes and tables, and a line of badges (all lower than two lines of text).
More than 200 are more than one group. This is about the screen; for paper see
"Pictures that stand together, on paper".

- Four ways (`together::layOut`, `PictureLayout.cpp`): *Side by Side*, rows of
  one height, about a third of the column's width, no picture cut or larger
  than it is, the last row no higher than the one before; *One Large, the Rest
  Small*, where a click on a small one shows it above, in room that stays the
  same for all of them; *Equal Tiles*, 3:2, cut; *One Below the Other*, each
  as a picture alone. The description (the alternative text, or else the
  title) is under each, in the muted colour, at most two lines; tiles have
  none, and the large one has "2 of 4" with it.
- Preferences has the way for all groups; "Pictures Together" in the
  right-click menu has it for one, kept in the reading layout in use, so for
  each number of columns. A group is found again by its pictures: the first
  that has a choice kept gives it, so text edited around the group, or a
  picture added at its end or before it, does not lose it.
- The bar on a picture sizes its whole group (in Side by Side the height of
  the rows): a picture larger than the others would break the rows. A picture
  sized while it was alone has that size again in One Below the Other.
- The paragraphs of a group are one row of the view (`RowInfo::joined`), drawn
  by one `RenderedBlock` whose document holds a character for each picture, so
  that carets, selections and copying are as in any paragraph. That document
  is never laid out by Qt, which would read every picture. Pictures are
  read from their files when they are first painted, those on screen only. A
  caret on the blank line between two of them, one opened as source, or one
  collapsed on its own, divides the group for as long as it is so.
- In an open foldable section a group is moved in with everything else there.
- In columns a group that fits a column is moved whole, as a picture is; a
  higher one breaks between its rows.
- A picture whose size is not known (missing, or not downloaded yet) has a
  place of 3:2 in the row; a group of which none is known shows as text.

**Point to enlarge** (`PicturePeek`): a pointer that rests on a picture for
half a second shows it large in a frame, if that makes it at least a quarter
wider: beside the picture where the window has most room, or else beside the
pointer, never under it nor over the bar. The pointer leaving the picture, a
key, a scroll, a click and the window losing the focus close it. It takes no
focus and no mouse events, reads the picture through the same cache as the
page and downloads nothing. Not for diagrams, nor for pictures carried in the
text (`data:`).

### Pictures that stand together, on paper

The same groups (`figures::pictureGroups`), with choices of their own for
printing: nothing on paper can be enlarged by pointing at it. By default each
picture prints full size, one below the other, as if there were no groups.

- **Choices.** For all groups `PrintSettings::picturesTogether`: Full size,
  Side by side while large enough, or Side by side. "Large enough" is an area
  of at least 156 points square (`MarkdownSource::largeEnough`): a 4:3
  picture 6.3 cm wide, in which the usual 10 point labels of a chart made 6.4
  inches wide print at about 4 points. A picture that is smaller than that
  alone may stand beside others as it is. One group's own choices, and a
  picture's place, width and "on its own", are `ItemChoices`, in the same list
  as those of figures and tables; only what differs is written.
- **Ready-made sets** (`PrintSet`) set three choices, no more: that one, the
  text columns and the margins. No set is stored; the window marks the one the
  choices match. Their cards show the first pages of the document printed so
  and how many there are, made from a `MarkdownSource` of their own in short
  steps, once the window's pages are done and nothing changed for a moment;
  "about 12 pages" while a picture is still to come. A document without groups
  shows neither cards nor the choice: two of the three would be the same.
- **Layout** (`together::layOutOnPaper`): the rows that take the least height
  with every picture large enough, at most six in a row, whole pictures. A row
  has one height, unless widths were chosen in it: a picture's width is then
  its share of the row, and a row in which each has one is full. A last row
  with fewer pictures is no higher than the one before. No picture is larger
  than it is, unless the group has a width by choice.
- **Rows of the source.** The pictures side by side are one row
  (`Row::group`), drawn by one `RenderedBlock` that is given their places, so
  they are read only when their page is painted; the rows of the others are
  empty (`Row::joinedTo`). Which pictures are in it changes the rows, so the
  document is parsed again then. The text under each picture and under the
  group are blocks of their own, made and let go as captions are.
- **Pages** end between two rows of a group, never in one; the text under a
  picture stays with it. A numbered group, or one placed at the top or bottom,
  moves whole if it fits a page (or a column), as a figure does.
- **Numbers.** Side by side a group is one figure: "Figure 2." and the group's
  own caption are under it, "(a)", "(b)" under its pictures. A letter belongs
  to the place, so it stays when the pictures change places. The mention of a
  figure that moved names the group.
- **Ids.** Pictures after the first in a paragraph are items as well
  ("figure-3.2-…"); they count nowhere else, so all other ids are as in
  earlier versions. A group's id ("group-1-…") is made of its pictures; its
  choices also keep their ids (`pictures`), so that the group is found when
  one was added or removed: it takes the choices of the group that had most of
  its pictures. Choices of a group or picture that is gone are kept, unused.
- A picture beside others has in a PDF the pixels it would have alone.
- A line of badges, and a group none of whose sizes is known, print as before.

**Dragging on the page** (`PrintDialogGroups.cpp`), in the Figures and Tables
tab: the gap between two pictures (their two widths change, the row stays
full), a picture onto another of its group (it takes that place), out of the
group and back, the side of a picture alone (its width), and that picture to
the top or bottom of the page. All of it writes the choices the lists write;
the Markdown file is never changed. Nothing is chosen until the button is let
go, so Escape has nothing to take back, and a drag is one step for Undo.
Meanwhile the page shows what dropping would print, laid out by a second
`MarkdownSource`; where that takes longer than 50 ms, or the document has more
than 40 pages, a sketch of the group made from the page drawn already
(`MarkdownSource::groupSketch`). With the focus on the page, Left and Right
change the chosen picture's width by one per cent, with Alt its place.

## Pseudocode

A fenced block whose info string is `pseudocode`, `pseudo` (the name Obsidian's
Pseudocode plugin uses) or `algorithm` shows as a typeset algorithm that looks as LaTeX's algorithm2e sets one (options
`ruled,linesnumbered,longend`), on screen, in print and in PDFs: thin rules
around "Algorithm N:" and the caption and under the last line, small bold line
numbers, bold keywords, conditions in italics, comments and `\SetKwFunction`
names in typewriter type, a vertical line down each block. The font is Latin
Modern whatever the text font is (`theme::algorithmFont`), at the text's size,
which is also the formulas' look. All dialects below get this one look. A
document's `header-includes` with `\usepackage[...]{algorithm2e}` sets the
vertical lines and `end` lines as in LaTeX (`lined`, `vlined`, `noline`;
`shortend`, the default there, `longend`, `noend`), and so do `\SetAlgoLined`
and the like in the block, which win. N counts these blocks in document order. The
core (`core/src/render/pseudocode.rs`) reads pseudocode.js's subset of
LaTeX's `algorithmic` (`\STATE`, `\IF`, `\FOR`, `\PROCEDURE`, `\CALL`,
...) and algpseudocode's spellings (`\State`, `\If`, ...), with or without
`\begin{algorithm}` and `\begin{algorithmic}`; inline math is drawn as in
paragraphs. algorithm2e's syntax gives the same look: statements ending in
`\;`, blocks in braces (`\If{c}{...}`, `\eIf`, `\uIf`/`\uElseIf`/`\Else`,
`\For`, `\ForEach`, `\While`, `\Repeat`, `\Switch`/`\Case`), `\KwIn` and
the like as unnumbered lines, `\tcp`/`\tcc` comments, and the commands
`\SetKwFunction`, `\SetKwProg`, `\SetKwInOut`, `\SetKw`, `\SetKwData` and
`\SetKwBlock` define. There is no switch between the dialects: the names they
share take algorithm2e's meaning when a body in braces follows, so a block
may mix them. algorithm2e's other layout settings are read and dropped, except
`\LinesNotNumbered` and `\Indp`/`\Indm`; semicolons are not
printed. Unknown commands show as written and unbalanced blocks are laid
out as well as can be. Over 128 KiB, 5000 lines or 32 nested blocks, or with
no lines at all, the source shows with the error, as a Mermaid error does.
No LaTeX package is loaded.
Only top-level blocks are typeset (as for Mermaid); it collapses like code
and takes no typing until opened.

LaTeX's own `\begin{algorithm}` (`algorithm*`, `algorithm2e`, `algorithmic`)
straight in the text is plain text on screen and in print, as in other
Markdown editors. A bar above the views says how many the file has and offers
"Put It in a Code Block" and "Not Now" (`BareAlgorithms`, one per file). The
first puts a ```` ```pseudocode ```` fence around each (longer if the text has
one in it), with blank lines around it where there are none, as one undo step,
the carets staying at their text; the second hides the bar until the file is
opened again. Only closed ones at the top level count; the bar does not show
in View Only, where nothing can be edited. The core finds them
(`core/src/algorithms.rs`) with the parser option `latex_algorithms` of the
comrak copy, 400 ms after typing pauses and only if the text has
`\begin{algorithm` in it; without, an edit costs a look at the characters
around it. A text over 256 K characters is looked through on a worker thread,
one over 8 M not at all. Format Document and table editing still read one, from
that line to the one with its `\end{...}` (or the end), as a block and leave
its lines as they are.

## Diagram files

A file that is one diagram (`.mmd`, `.mermaid`, `.dot`, `.gv`, or one whose
language is set to Mermaid or dot) has the view modes of Markdown: Source,
Source / Visual, Visual Editor and View Only, starting in the default mode of
Preferences. `RenderOptions::diagram` makes the core give the whole text as
one diagram block, so all that works on a diagram in a document works here
(size, zoom, its own tab). One over 100 KiB, which the renderers refuse, opens
and prints as plain text, without the modes (`TextFile::diagram`); one that
grows past it while open shows its source in parts, as long code does, with
the error under it. What edits Markdown (formatting, tables, outline,
Format Document) is off. It prints as a document holding just that diagram.

## Table editing

Pipe tables (GFM) can be edited without touching the pipes. The work is text
to text, in `core/src/table.rs` (rows, columns, alignment, sorting,
transposing, one cell; the result is always aligned like Format Document
does), called through `vn::md::tableEdit`.

- Format > Table > Insert Table, and the same submenu in the context menu of
  any editable Markdown view: a grid of 8 x 10 squares (pointing picks rows,
  counting the header, by columns; the arrow keys and Enter work too), and
  Insert Table of Custom Size... for a larger table (a Rows x Columns
  dialog, up to 200 x 50). The table commands below are enabled while the
  menu is open, from the caret's table; the context menu has them inside a
  table. No default shortcuts.
- In the visual editor a new table stays rendered and opens its first
  header's cell box, its text selected to type over; when nothing follows
  the table, a blank line and a line to type on are added after it.
- In the Markdown views, Tab and Shift+Tab move between cells (selecting the
  cell's text), Tab in the last cell adds a row, and Enter adds a row below.
  Nothing is rewritten while moving or typing.
- Visual editor: a table holding the caret shows a floating toolbar (rows,
  columns, alignment, a More menu) above it, no wider than the column the
  table is in (or the window): buttons that find no room, the alignments
  first, are left to the More menu. The table is realigned once the caret
  has left it after an edit (one undo step; the other views leave tables
  alone until Realign).
- Visual editor, editable: a click on a cell of a rendered table opens a
  text box over that cell with its Markdown source instead of opening the
  whole table as source. Enter, clicking elsewhere or leaving the view
  writes the cell back (a `|` is escaped, line breaks become `<br>`) and
  realigns the table; Esc drops the edit; Tab, Shift+Tab, Up and Down
  continue in another cell (Tab after the last cell adds a row). The table
  toolbar and the Table menu act on that cell. A table is edited this way
  only if the block is exactly one pipe table; to edit its source, move the
  caret into it with the keys and type. Read-only views do not open the box.
  What is typed is only in the box until it ends, so everything that looks
  for unsaved changes, saves, packs, backs up at the end of the app or moves
  a tab first calls `TextFile::takeCellText()` (as printing does): it writes the text of the
  boxes open on the file into the document. The box stays open; Esc then
  still brings back the text it opened with. A box nobody typed in changes
  nothing. Typing in it starts the automatic save as other typing does.
- Visual editor, editable: cells, rows and columns of a rendered table
  (pipe or HTML; not read-only views) are selected as in a word processor.
  A thin band above the table's columns points a down arrow (a cursor
  drawn from a small pixmap), and one left of its rows a right arrow; a
  click there selects that column or row, a drag along it several, Shift+click
  extends. Dragging from one cell to another selects the rectangle between
  them (a click without a drag still opens the cell box; a drag from a cell
  no longer selects text). The selection is painted over the table in the
  theme's selection colour; Esc, a click elsewhere or the next edit drops it,
  Delete or Backspace clears the cells' text. The context menu over a
  selection offers Insert N Rows Above/Below, Delete N Rows, Insert N Columns
  Left/Right, Delete N Columns, Align Columns, Clear Cells and then the Table
  menu (singular for one); the toolbar's buttons act on the selection too.
  Each is one undo step, made by one edit in the core
  (`table::edit_range`: rows and columns counted from the first or last
  selected; Delete Rows skips a pipe table's header, and all the body rows
  leave one empty; the last column stays). The row and column commands are
  off for HTML tables with merged cells. Where two rows meet at the table's
  left edge, or two columns at its top edge, a plus and a line across the
  table show; a click inserts a row or column there. Nothing is looked up
  while pointing but the table's cell edges, found once for each render
  (`RenderedBlock::tableGrid`); only the mark and the selection's rectangle
  are painted again. In Columns a table may show in parts, with its header
  over each: every part has the bands, the marks and its piece of the
  selection's shade, and the toolbar is over the part in use.
- A table is found by the same rules as the formatter (header and delimiter
  lines with as many cells, rows with a leading and closing pipe, quote and
  list prefixes, not inside fenced code). Rows with fewer cells get empty
  ones; extra cells are dropped, as GFM does. The lookup reads only the run
  of pipe-ended lines around the caret (kept across edits in it) and a list
  of the document's fence lines, so a keystroke in a long table or a long
  document stays cheap; whether a table over 500 lines is aligned is not
  checked (Realign stays enabled for it). An edit replaces only the lines
  that differ from the table as it was (a realign after typing in one row
  is a change of that row, unless the row became the widest of a column).
- HTML tables (`core/src/html_table.rs`): a `<table>` that starts a line
  (after at most three spaces) in an HTML block, outside fenced code, is
  edited with the same commands, toolbar and cell box. An edit changes only
  what it must in the source (attributes, comments, indentation and the
  layout of the rows are kept; a new row or cell copies its neighbour's
  layout, with empty cells); end tags HTML lets out (`</td>`, `</tr>`) are
  understood. Row 0 is a header only if it is in `<thead>` or all `<th>`.
  Alignment is an `align` attribute on each cell of the column (a
  `text-align` in a `style` is taken out). A cell is written as typed (it is
  HTML, Markdown is not read inside an HTML block); a line break becomes
  `<br>`, as a blank line would end the block. Tables with merged cells
  (`colspan`, `rowspan`) only have their cells' text edited; Transpose
  writes the table anew. Realign does not apply. Tab and Enter keep their
  usual meaning in HTML source. The cell box opens on a rendered HTML block
  that shows nothing but the table (it may be inside a `<div>`).
- Convert to HTML Table / Convert to Pipe Table: a pipe table becomes a
  `<table>` with `<thead>`/`<tbody>` (each cell's Markdown rendered to HTML;
  not for tables in lists or quotes; a blank line is added after it when
  text follows), and an HTML table without merged cells or `<pre>` whose
  block is only the table becomes a pipe table (white space collapsed, `|`
  escaped, row 0 the header).

## Preferences

xed-style dialog under Edit > Preferences (Ctrl+,). Left category list:
Editor, Markdown, Save, View, Shortcuts. Bold headings, indented rows,
switches. Buttons: Help and Close; changes apply immediately. No search box.

- Shortcuts: click a row and press keys; warns on conflicts; per-row reset
  and Reset All.
- Markdown > Justify text: Off, In columns (default) or Everywhere (see
  "Justified text").
- Markdown > Remote images: Ask before loading (default) or Never load.
- Markdown > Math macros: a Command / Expands to table (`\RR` to
  `\mathbb{R}`), as the old `markdown.math.macros` setting.
- Markdown > Images > Pictures together: Side by Side (default), One Large,
  the Rest Small, Equal Tiles or One Below the Other; Enlarge pictures when
  pointing at them (on by default). See "Pictures that stand together".
- Markdown > Images: the size of the decoded-picture cache
  (`performance/pictureCacheMiB`, 16-2048 MiB, default 128), applied live to
  all windows; pictures are only kept while their document is open.

## Kept beside a document

What the user sets for one document while reading or printing it is in a
folder beside it, named after the whole file name (`src/layouts`):

    notes.md
    notes.md.layout/
        reading/scroll.json, 2 columns.json, On the train.json
        printing/2026-12-28 03.15.json, Handout.json

Nothing is made before there is something to keep: no folder for opening a
document, nor for a change of columns. When the last file goes, so do the
folders. A document without a file has its layouts in memory until its first
save. Save As (`ReadingLayouts::moveTo`) copies the layouts, and the records
of prints, unless the new name has its own; the old document keeps its files.

Rules for every file (`LayoutFolder.h`), as the folder may come with a
document from someone else:

- JSON a person can read, with "format" and "version". What this version does
  not know in it stays when it is written again, and "version" never goes
  down. A file is what its content says, whatever its name.
- Read only if it is an ordinary file of at most 4 MiB, at most 1000 in a
  part. A file that is broken, too large, of another format or a link is left
  as it is; what would have gone there gets another name ("1 column (2).json").
- Never through a link: not the folder, not the two in it, not a file.
  Written whole or not at all (`print::ReplacingFile`).
- No path of this computer, no user, computer or printer name.
- A name the user gives is kept in the file; the file's own name is that made
  safe for Windows, macOS and Linux (`safeFileName`).

**Reading layouts** (`ReadingLayouts`, one for a document and shared by its
tabs, owned by `TextFile`). One for each view: Scroll, 1 column, 2 columns
and so on (the number shown, not the number asked for), and any the user
named. A view without one shows the nearest one's: fewer columns first, then
more, then Scroll. A change there makes its own, starting from that. A file:

    {
        "format": "visual-notepad-reading-layout", "version": 1,
        "columns": 2,                       0: Scroll
        "changed": "2026-12-28T08:15:00Z",
        "name": "On the train",             only a named one has these two
        "charactersPerColumn": 60,
        "pictures": [
            { "address": "img/a.png", "size": 0.8 },
            { "address": "img/a.png", "which": 2, "size": 1.3 },
            { "diagram": "5e1c...", "size": 0.5, "goneSince": "2026-12-20" }
        ],
        "pictureGroups": [
            { "address": "img/a.png", "show": "large", "large": 2, "size": 0.8 }
        ]
    }

- "size" is relative to the size that fits. A picture is known by its address
  as the document has it and which of that address it is ("which", from 1),
  a diagram by a hash of its code (`FigureIndex.h`), so text edited around
  it, or its moving, does not lose its size. An address that is a path on
  this computer or the network, or holds a password, is there only as a
  hash ("addressHash"). The one diagram of a diagram file is "document".
  Editing a diagram's code inside a document makes it another one.
- "pictureGroups" (from 0.0.27 on; a file without it is as before) are what
  was chosen for pictures that stand together, by the group's first picture:
  "show" is "side", "large", "tiles" or "below" (none: as in
  Preferences), "size" that of the group, "large" the one shown large, from 1.
- A size whose picture is gone is noted with the day ("goneSince") and
  dropped after 30 days; at most 200 such are kept in a layout.
- Written by a helper thread a second after a change, and at once when a tab
  closes and when the app quits. Only the views changed here are written. The
  folder is looked at again when a window is activated and when the menu
  opens; a view changed here and not written yet wins.
- If the folder cannot be written, the layouts stay in memory and the status
  bar says so once.
- View > Reading Layout lists them, a check mark at the one in use: the
  views (at their right when they changed, or whose sizes they show), the
  named ones, Save As…, Rename…, Delete… and Forget Changes, which says what it takes
  away: the picture sizes and groups of this view (there is no undo). Save As…
  keeps the number of columns shown, their width, the sizes and the groups; choosing it brings all
  of them back. A named layout is in use until another number of columns or
  Scroll is chosen; a new width goes into it. Delete… (only for the named one
  in use) asks first, then takes away that layout and its file at once; every
  tab that showed it keeps its columns and width and shows that view's own
  sizes. If the file cannot be taken away (a folder that cannot be written, a
  link, a file broken since) it says why and the layout stays. The menu is grey in Source and
  for files without a rendered view; more columns than fit are grey in it.

**Records of prints** (`PrintRecords`): one for each different set of print
settings, named by the local date and time of the first print (with the
seconds, then a number, if the name is taken). Printing with the same
settings again changes only "lastPrinted"; "alias" is the name the user gave.
"settings" is what a print settings file holds (`PrintSettings::toJson`: ids
and numbers, page ranges and captions the user typed; no printer). The
`notes.md.v1.vnprint` files from before are listed and read too, never
changed. "pages" is how many pages were printed the last time, if known.

The Print window adds a record after a Markdown document that has a file was
printed or saved as PDF, and only then; it asks nothing. The paper, the
orientation and the pages are those of the system's print window, if they
were changed there. A record that cannot be written holds nothing up: the
status bar says so, once for a document. The window starts from the last
print, else from the last choices used, but always with all pages: the last
print's range comes back when that print is chosen, also if the list shows it
already (one step for Undo). "Printed before" lists the records (by name, or
by date and time as the system writes them), the old files, "Defaults" (the
last choices used) and "Open Settings File…". Rename… and Delete… are for the
record chosen. The list is read again when the window is activated, and a
record is read again when it is chosen.

At most 50 records without a name are kept (`PrintRecords::mostUnnamed`): a
new one takes the place of the oldest. Named ones, old files and a newer
version's records only go when the user deletes them.

**Undo in the Print window** (`PrintDialog::endStep`). A step is the whole
`PrintSettings` before and after, with what they came from ("Printed
before"), so a new choice is in it by itself. `endStep()` compares the choices
with those after the last step and makes one if they differ; every control
calls it. What changes the choices as it goes (an arrow key held down on the
page) uses `setItemsChoices(choices, false)` meanwhile and calls `endStep()`
once at its end. Typing in the page numbers is one step until the field is left. In a
text field Ctrl+Z undoes the typing there first. The steps go with the window.
A caption written to the document is the document's own edit, not a step.

## A document in one file

A pack ("notes.textpack") is one document with its pictures, reading layouts
and records of prints in one file, to send or to keep: a TextPack
(<https://textbundle.org/spec/>), which other Markdown apps open too. It is a
ZIP of a TextBundle folder:

    Notes.textbundle/
        info.json              version 2, type net.daringfireball.markdown
        text.md
        assets/a.png
        reading/, printing/    as in "notes.md.layout"

The packages tell the system of the file type, with Visual Notepad as one of
the apps for it (never the default by itself, as for Markdown): on macOS the
type the TextBundle specification names (`org.textbundle.compressed`,
imported), on Windows the ending beside Markdown's, on Linux
`application/x-textpack` (packaging/linux/visnotepad-mime.xml; not a
registered name, but what other Linux apps declare).

**Making one** (`src/pack/PackDocument`). Only File > Pack into One File makes
a pack of a document. The document and its files stay as they are; the pack is
of the text on the screen. As it is made to be sent:

- Every picture the document shows from this computer goes into assets/, each
  file once, and the packed text has the new addresses (`repoint_pictures` in
  `core/src/pictures.rs` changes the addresses and nothing else, but for the
  quotes around one in HTML). Two files of
  one name: the second is "a-2.png". Web pictures keep their addresses, and
  nothing is downloaded.
- A picture that is missing, or that the app could not read as one, gets an
  address in assets/ all the same: no address the app writes says where on
  this computer anything was. Links stay as the user wrote them.
- One question before, only if there is something to say: files from outside
  the document's folder that go in (a link in the folder to a file elsewhere
  counts as outside), pictures that stay out, links that name folders of this
  computer. Afterwards the links to files that are not in the pack are listed.
- Of a pack that is open the command makes a clean copy to send, under another
  name ("notes copy.textpack"); the open pack is not changed. In go the files
  in assets/ that the text shows or links to, under the names they have. Out
  stay pictures the text no longer shows, other files it does not name, the
  entries of other apps and their keys in info.json. The question says how many
  of each stay out. (Save As copies the pack with all that is in it.)
- Layouts and records of prints name pictures by their addresses, so those are
  changed too (`Plan::figures`, `Plan::items`): the figures of both texts are
  walked side by side.

**A pack that is open** (`src/pack/Pack`) is a `TextFile` like any other: the
file on disk, its hash and what others do to it are the pack's; the document
is the text in it. It is unpacked in `<data folder>/packs/<process>/<number>/`,
and `bundle/` in there is the document's folder (`TextFile::contentFolder`,
`layoutFolder`) for its pictures and layouts.

- Always read on a helper thread, and written on one from 8 MiB up.
- A save writes the whole pack anew beside it and puts it in its place.
  Entries the app does not know, and pictures whose names it would not unpack,
  are copied as they are, header and all (`kept.zip`). A picture in it that
  the text no longer shows stays in it; one pasted since the last save and
  taken out again does not go in.
- If the unpacked text could not be written at a save, `state.json` says so:
  after a crash the text saved last is read from the pack, not from there.
  And if neither the folder nor the pack can be read at a restart, the text
  comes back alone, and Save asks before it replaces the pack.
- A change of a layout is written into the pack with the next save, or when
  the last tab closes, with the text as last saved. (Not a second later, as
  beside a document: it is the whole pack each time.) Not if the pack was
  changed by another program meanwhile. Prints are kept in it the same way; a
  Print window holds the document's file, so that a print made after its tab
  closed gets into the pack when the window closes. If the pack can only be
  read, the status bar says so.
- A picture pasted or dropped goes into assets/, whatever folder Preferences
  names.
- Save As a .md or .markdown unpacks it: assets/ beside the text, layouts in
  its layout folder. It asks before it replaces other files in assets/. Save
  As a .textpack is only for packs: of a document it would be half of one.
- A link leads to a file in assets/, else beside the pack. A text in assets/
  is not opened in a tab: its changes would be gone with the folder.
- The folder is only the user's (0700) and goes when the last tab closes. The
  session file names it when there is unsaved text (`packFolder`), so that
  pictures pasted since the last save come back after a crash too. A lock file
  beside `<process>/` says whether that process is still there; what others
  left is removed at the next start, but for what the session names.

**Packs from strangers** (`core/src/pack.rs`, our own reader on flate2: what
matters here is what it refuses). Only info.json, text.*, assets/, reading/ and
printing/ are unpacked, and only under names that are plain on every system: no
"..", no drive, no backslash, no device name, no link, no two that differ only
in case. At most 10,000 entries, 512 MiB for one, 2 GiB for all and a hundred
times the size of the pack, counted while unpacking. Encrypted, split and
damaged ones are refused with a sentence, as are two entries of one name and
entries that lie over each other. Nothing in a pack is opened or run by itself,
and web pictures need the same consent as in any document. The folder a pack
has its files in can have any name that leads nowhere else, as the pack is
written again with it; entries the app does not know whose names do, links and
devices are left out then. Of
its layouts and its prints, 16 MiB are unpacked (what is beyond stays in the
pack as it is) and 8 MiB each are read, the newest first.

**Other apps.** Some write a pack again with only what the standard names in
it, but keep what is in info.json. So a copy of reading/ and printing/ is there
as well, under `io.github.busfred.visnotepad`, if they are 64 KiB or less
together; it is used when a pack has neither folder.

A `.textbundle` (the folder, not zipped) cannot be opened as a document.

## Shortcuts

Follow VS Code's Windows/Linux defaults, with Notepad touches: Ctrl+Q quits,
Ctrl+0 returns zoom to the default zoom level. On Linux, Format Document is
Ctrl+Shift+I, Add Cursor Above/Below is Shift+Alt+Up/Down, Copy Line is
Ctrl+Shift+Alt+Up/Down.

## Open questions

- Raw HTML in Markdown: Qt's rich text supports only a subset.

## Milestones

1. Window, menus, tabs, status bar; multi-cursor editor core with
   highlighting. *Done.*
2. Find/replace bar, Preferences with custom shortcuts. *Done.*
3. Visual Editor and Source / Visual modes. *Done.*
4. Math (MicroTeX) and Mermaid (mermaid-rs-renderer). *Done.*
5. Links, encodings, session restore, editor groups and tab dragging,
   Markdown conveniences. *Done; needs testing on a real desktop.*
6. Packaging for Windows and Linux, x86-64 and ARM64. *Deferred until
   the user is satisfied with the app.*

The Markdown parser is comrak (markdown-rs was 170x slower on large
files). MicroTeX's res/greek and res/cyrillic fonts are GPLv3; review
before distribution.

## Diagram text size

`markdown/diagramFontSize` (Preferences > Markdown > Diagrams) is in points,
0 for the diagram theme's own size (14 units for "Match app"). A diagram
is drawn in units that are pixels at 100 %, and the renderer sizes its boxes
from the text size, so a bigger size gives bigger boxes, not just bigger
letters. One point of body text is `pixelsPerPoint` units (Qt's own
conversion, 96/72 at 96 dpi; on a page, 1/96 inch units, so 96/72 too), so N
points of diagram text is as big as N points of body text at 100 % zoom,
unless the diagram is shrunk to fit its figure box. A diagram that says
`%%{init: {'themeVariables': {'fontSize': '18px'}}}%%` (a number, or
`px` or `pt` units) uses that instead, within the limits below
(`effective_font_size` in `core/src/mermaid.rs`); merman is then given that
size and kept from changing it.
Sizes are kept between 4 and 128 units. Cached diagrams are keyed by the
size, and printing uses the same setting. Graphviz diagrams take the same size
(`core/src/graphviz.rs`); DOT has no init line, and a node's or edge's own
`fontsize` wins, within the same bounds.

Graphviz diagrams draw a subset of DOT, the one layout-rs 0.1.3 reads
(`core/src/graphviz.rs`); what it cannot read is a "DOT syntax error" shown
under the source.

- Read: `graph`, `digraph` and `strict` (duplicate edges are still drawn);
  node statements, edge chains (`a -> b -> c`, `--` without heads), ports on
  record fields (`a:f0 -> b`), `node`, `edge` and `graph` defaults,
  `name=value` graph attributes, and subgraphs and `{ ... }` scopes for
  their defaults. Names are quoted or start with an ASCII letter or digit;
  keywords are lower case only. `\n`, `\l` and `\r` end a label's line (all
  lines centred).
- Drawn from attributes: `label`, `shape`, `style` (`filled`, `rounded`;
  edges `dashed`, `dotted`, `invis`), `color`, `fillcolor`, `fontsize`,
  `penwidth`, and `rankdir` (`TB`, `LR`, and `RL`, `BT` as `LR`, `TB`
  mirrored). Shapes: `box` (`rect`, `rectangle`, `square`), `plaintext`
  (`plain`, `none`), `circle`, `doublecircle`, `record` and `Mrecord`;
  every other shape (`ellipse`, `diamond`, ...) is an ellipse.
- Not drawn: clusters (a `subgraph cluster_x` lays out as any subgraph, with
  no box or label), the graph's own label, `xlabel`, fonts and font colours,
  arrowhead kinds and `dir`, `rank=same` and other layout attributes; they
  are read and left out. Not read (a syntax error): HTML labels
  (`label=<...>`), and subgraphs as edge ends (`a -> {b c}`).
- A graph without nodes (`digraph {}`) draws nothing, as a Mermaid diagram
  with only its header does. A graph too large to lay out quickly is
  "diagram too large" (the limits are at the top of `graphviz.rs`).

A diagram tells the app the size of its text (`DiagramDrawing::font_size`;
a Graphviz diagram's is that of nodes and edges that set none). In the
Visual view (editor, View Only, Scroll and read mode's Columns) a
diagram wider than the column is shrunk only as far as keeps its text at
least the floor (`RenderContext::diagramTextFloor`): the setting when one is
set (so the diagram keeps its size), else 0.9 of body text, the size
footnotes have and the smallest text the view draws. A diagram still wider
than the column keeps that width: it is cut at the column's edges with a
thin scrollbar under it and slides sideways (Shift+wheel, a sideways wheel
or touchpad swipe, a finger, the scrollbar; read mode: not the finger, whose
sideways swipe turns the page), as read mode slides wide tables and
equations. Sliding repaints only; nothing is laid out again. The figure box's
height limit still holds (a screen's, a read column's), and the − of the
figure bar can still make it smaller. Printing has no floor: a diagram
shrinks to the page as before. The rule is any diagram's (a block drawn from
a `DiagramDrawing`: Mermaid and Graphviz), not one kind's.
