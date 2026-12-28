//! Fenced `pseudocode` (`pseudo`, `algorithm`) blocks typeset as an
//! algorithm: a title line ("Algorithm N:" and the caption) between rules, then
//! numbered lines with bold keywords, indented by their nesting.
//!
//! The input is the LaTeX `algorithmic` subset pseudocode.js reads (`\STATE`,
//! `\IF`, `\FOR`, ...), also in the mixed-case spellings of algpseudocode
//! (`\State`, `\If`, ...), inside `\begin{algorithm}` and
//! `\begin{algorithmic}` or without them. Inline math (`$...$`, `\(...\)`)
//! becomes `vn-math:N` pictures, as in paragraphs.
//!
//! algorithm2e's syntax is read too, with the same look: statements end with
//! `\;`, blocks hold their lines in braces (`\If{cond}{lines}`, `\eIf`,
//! `\uIf`, `\ForEach`, ...), `\KwIn{...}` and the like are unnumbered lines,
//! `\tcp`/`\tcc` are comments, and `\SetKwFunction`, `\SetKwProg`,
//! `\SetKwInOut`, `\SetKw`, `\SetKwData` and `\SetKwBlock` define commands.
//! There is no switch between the two: what only algorithm2e has always
//! works, and the names both have (`\If`, `\For`, `\While`, `\Else`,
//! `\Repeat`, `\Return`) take algorithm2e's meaning when its braces follow
//! (`\If{cond}{` is a block in braces, `\If{cond}` then lines up to `\EndIf`
//! is algpseudocode's), so a block may mix them. Layout settings
//! (`\SetAlgoLined`, `\DontPrintSemicolon`, ...) are read and change
//! nothing, except `\LinesNotNumbered`/`\LinesNumbered`, `\SetAlgoNoEnd`
//! and `\Indp`/`\Indm`. Semicolons are not printed (pseudocode.js has none).
//!
//! The text is a stranger's: its size and nesting are bounded, a command not
//! known here is shown as it is written, and blocks left open or closed twice
//! are laid out as well as can be. Only a block over the limits, or with
//! nothing to show, is an error (the app then shows the source with it).
//!
//! The look is LaTeX's (algorithm2e with `ruled,linesnumbered,longend`):
//! conditions in italics, comments in typewriter type, vertical lines down
//! the blocks. A document's `\usepackage[...]{algorithm2e}` (see
//! `Style::of_front_matter`) and settings like `\SetAlgoVlined` change the
//! vertical lines and the `end` lines as they do there.
//!
//! The HTML is for Qt's rich text, and the app finishes the layout (see
//! `layOutAlgorithm` in BlockRenderer.cpp): the first paragraph is the title,
//! marked `-qt-user-state:0`, with the kind of vertical lines (`Lines`) in
//! its `-qt-block-indent`; each other paragraph is one line, its nesting
//! in `-qt-block-indent` and its number, if it has one, in `-qt-user-state`
//! (0 for a statement after `\LinesNotNumbered`; none for `Require:` and the
//! like, which are not numbered and do not nest). What `\Indp` moves a line
//! in by, which has no vertical line, is levels in `text-indent`. A comment
//! at the end, `<!--feet 3:1 3:0-->`, lists the feet of vertical lines: the
//! paragraph (the title is 0) and the level of the block. The app
//! draws the rules, the vertical lines and the numbers and turns the nesting
//! into margins, all from the font's size.

use std::collections::HashMap;
use std::fmt::Write as _;

use super::{escape_into, write_line_marker};

/// Longer sources are not typeset (the source is shown with an error).
pub const MAX_BYTES: usize = 128 * 1024;
/// At most this many lines.
pub const MAX_LINES: usize = 5000;
/// Blocks (`\IF`, `\FOR`, ...) nested deeper than this are an error.
pub const MAX_DEPTH: usize = 32;
/// Braces nested deeper than this in a line show their text as written; the
/// text is rendered by recursion, once per level.
const MAX_GROUP_DEPTH: usize = 32;
/// The typeset HTML may not be longer (commands the text defines can repeat
/// their text): longer is an error.
pub const MAX_HTML: usize = 4 * 1024 * 1024;
/// A defined command's text longer than this leaves it undefined.
const MAX_MACRO: usize = 1024;

/// Whether a fenced block with this language (the first word of its info
/// string) is an algorithm. (`pseudo` is what Obsidian's Pseudocode plugin
/// uses.)
pub fn is_pseudocode(lang: &str) -> bool {
    ["pseudocode", "pseudo", "algorithm"].iter().any(|name| lang.eq_ignore_ascii_case(name))
}

/// The vertical lines down the blocks.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Lines {
    /// `lined`: beside a block's lines.
    Lined = 0,
    /// `vlined`: with a foot, which stands for the `end` line.
    Vlined = 1,
    /// `noline`.
    None = 2,
}

/// The `end` lines of blocks in braces.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum End {
    /// `longend`: `end if`.
    Long,
    /// `shortend`: `end`.
    Short,
    /// `noend`.
    None,
}

/// How algorithm2e's options have blocks look.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Style {
    lines: Lines,
    end: End,
}

impl Default for Style {
    fn default() -> Self {
        Style {
            lines: Lines::Lined,
            end: End::Long,
        }
    }
}

impl Style {
    /// Changed by an option of the package, or by the setting `\SetAlgo...`
    /// of the same meaning.
    fn set(&mut self, option: &str) {
        match option {
            "lined" | "SetAlgoLined" => self.lines = Lines::Lined,
            "vlined" | "SetAlgoVlined" => self.lines = Lines::Vlined,
            "noline" | "SetAlgoNoLine" => self.lines = Lines::None,
            "longend" | "SetAlgoLongEnd" => self.end = End::Long,
            "shortend" | "SetAlgoShortEnd" => self.end = End::Short,
            "noend" | "SetAlgoNoEnd" => self.end = End::None,
            _ => {}
        }
    }

    /// As `RenderOptions::algorithm_style`: 0 for the usual style.
    pub fn code(self) -> u8 {
        self.lines as u8 + 3 * self.end as u8
    }

    pub fn of_code(code: u8) -> Style {
        Style {
            lines: [Lines::Lined, Lines::Vlined, Lines::None][usize::from(code % 3)],
            end: [End::Long, End::Short, End::None][usize::from(code / 3 % 3)],
        }
    }

    /// As pandoc's `header-includes` ask for with
    /// `\usepackage[vlined]{algorithm2e}` (from LaTeX's defaults then: a
    /// plain `end`); the usual style without it.
    pub fn of_front_matter(yaml: &str) -> Style {
        for line in yaml.lines() {
            let line = line.split(['%', '#']).next().unwrap_or_default();
            let Some((before, _)) = line.split_once("{algorithm2e}") else {
                continue;
            };
            let (command, options) = match before.trim_end().strip_suffix(']') {
                Some(b) => b.rsplit_once('[').unwrap_or((b, "")),
                None => (before, ""),
            };
            if !command.trim_end().ends_with("\\usepackage") {
                continue;
            }
            let mut style = Style {
                lines: Lines::Lined,
                end: End::Short,
            };
            for option in options.split(',') {
                style.set(option.trim());
            }
            return style;
        }
        Style::default()
    }
}

/// A typeset algorithm: its HTML and the TeX of each `vn-math:N` in it.
#[derive(Debug)]
pub struct Algorithm {
    pub html: String,
    pub math: Vec<String>,
}

/// The algorithm `code` (the block's text, without fences) typeset as
/// "Algorithm `number`"; `math` as the Markdown math setting. Its source lines
/// start on line `first_line` of the block (1 below a fence, which is line 0).
pub fn render(
    code: &str,
    number: usize,
    math: bool,
    first_line: usize,
    style: Style,
) -> Result<Algorithm, String> {
    if code.len() > MAX_BYTES {
        return Err(format!("longer than {} KiB", MAX_BYTES / 1024));
    }
    let mut parser = Parser::new(code, math, style);
    parser.run()?;
    if parser.lines.is_empty() && parser.caption.is_none() {
        return Err("no algorithm lines (\\STATE, \\IF, ...)".to_string());
    }
    if parser.expanded > MAX_HTML {
        return Err(format!(
            "longer than {} MiB typeset",
            MAX_HTML / 1024 / 1024
        ));
    }
    let algorithm = parser.finish(number, first_line);
    if algorithm.html.len() > MAX_HTML {
        return Err(format!(
            "longer than {} MiB typeset",
            MAX_HTML / 1024 / 1024
        ));
    }
    Ok(algorithm)
}

/// A command the text defines with algorithm2e's `\SetKw...`: its text,
/// rendered.
#[derive(Clone, Debug)]
enum Macro {
    /// `\SetKwFunction`: the name in small capitals, then `(arguments)`.
    Function(String),
    /// `\SetKw`: a bold word.
    Keyword(String),
    /// `\SetKwData`: a word.
    Data(String),
    /// `\SetKwInOut`, `\SetKwInput`: an unnumbered line, `Text: ...`.
    InOut(String),
    /// `\SetKwProg`: a block, `Text name after`, its lines, `end`.
    Prog {
        text: String,
        after: String,
        end: String,
    },
    /// `\SetKwBlock`: a block, `begin`, its lines, `end`.
    Block { begin: String, end: String },
}

/// algorithm2e's settings: read with their arguments and dropped. The number
/// is how many arguments in braces each takes.
const SETTINGS: &[(&str, usize)] = &[
    ("DontPrintSemicolon", 0),
    ("PrintSemicolon", 0),
    ("LinesNumberedHidden", 0),
    ("SetNoFillComment", 0),
    ("SetFillComment", 0),
    ("SetSideCommentLeft", 0),
    ("SetSideCommentRight", 0),
    ("nl", 0),
    ("BlankLine", 0),
    ("centering", 0),
    ("IncMargin", 1),
    ("DecMargin", 1),
    ("SetAlgoNlRelativeSize", 1),
    ("SetAlgoCaptionSeparator", 1),
    ("SetAlgoHangIndent", 1),
    ("SetAlgoSkip", 1),
    ("SetAlgoInsideSkip", 1),
    ("SetVlineSkip", 1),
    ("SetAlCapFnt", 1),
    ("SetAlCapNameFnt", 1),
    ("SetAlTitleFnt", 1),
    ("SetAlFnt", 1),
    ("SetAlCapSty", 1),
    ("SetAlCapNameSty", 1),
    ("SetAlgoRefName", 1),
    ("RestyleAlgo", 1),
    ("SetCommentSty", 1),
    ("SetFuncSty", 1),
    ("SetFuncArgSty", 1),
    ("SetKwSty", 1),
    ("SetArgSty", 1),
    ("SetDataSty", 1),
    ("SetProcNameSty", 1),
    ("SetProcArgSty", 1),
    ("SetInd", 2),
    ("SetKwComment", 3),
    ("SetNlSty", 3),
    ("SetAlgorithmName", 3),
];

/// The blocks that close with their own end command.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Frame {
    If,
    For,
    While,
    Repeat,
    Procedure,
    Function,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Cmd {
    Begin,
    End,
    Caption,
    Label,
    State,
    Return,
    Print,
    Require,
    Ensure,
    Input,
    Output,
    If,
    ElsIf,
    Else,
    EndIf,
    For,
    ForAll,
    EndFor,
    While,
    EndWhile,
    Repeat,
    Until,
    Procedure,
    EndProcedure,
    Function,
    EndFunction,
    Break,
    Continue,
    // algorithm2e's own.
    Semicolon,
    KwIn,
    KwOut,
    KwData,
    KwResult,
    EIf,
    UIf,
    ElseIf,
    UElseIf,
    UElse,
    ForEach,
    Switch,
    Case,
    UCase,
    Other,
    BlockBegin,
    OneLine(&'static str),
    Tcp,
    Tcc,
    SetKwFunction,
    SetKwProg,
    SetKwInOut,
    SetKw,
    SetKwData,
    SetKwBlock,
    LinesNumbered,
    LinesNotNumbered,
    Style,
    Indp,
    Indm,
}

/// The commands that make lines, in pseudocode.js's spellings and
/// algpseudocode's.
fn line_command(name: &str) -> Option<Cmd> {
    Some(match name {
        "begin" => Cmd::Begin,
        "end" => Cmd::End,
        "caption" => Cmd::Caption,
        "label" => Cmd::Label,
        "STATE" | "State" => Cmd::State,
        "RETURN" | "Return" => Cmd::Return,
        "PRINT" | "Print" => Cmd::Print,
        "REQUIRE" | "Require" => Cmd::Require,
        "ENSURE" | "Ensure" => Cmd::Ensure,
        "INPUT" | "Input" => Cmd::Input,
        "OUTPUT" | "Output" => Cmd::Output,
        "IF" | "If" => Cmd::If,
        "ELSIF" | "ELIF" | "ElsIf" => Cmd::ElsIf,
        "ELSE" | "Else" => Cmd::Else,
        "ENDIF" | "EndIf" => Cmd::EndIf,
        "FOR" | "For" => Cmd::For,
        "FORALL" | "ForAll" => Cmd::ForAll,
        "ENDFOR" | "EndFor" => Cmd::EndFor,
        "WHILE" | "While" => Cmd::While,
        "ENDWHILE" | "EndWhile" => Cmd::EndWhile,
        "REPEAT" | "Repeat" => Cmd::Repeat,
        "UNTIL" | "Until" => Cmd::Until,
        "PROCEDURE" | "Procedure" => Cmd::Procedure,
        "ENDPROCEDURE" | "EndProcedure" => Cmd::EndProcedure,
        "FUNCTION" | "Function" => Cmd::Function,
        "ENDFUNCTION" | "EndFunction" => Cmd::EndFunction,
        "BREAK" => Cmd::Break,
        "CONTINUE" => Cmd::Continue,
        ";" => Cmd::Semicolon,
        "KwIn" => Cmd::KwIn,
        "KwOut" => Cmd::KwOut,
        "KwData" => Cmd::KwData,
        "KwResult" => Cmd::KwResult,
        "KwRet" => Cmd::Return,
        "eIf" => Cmd::EIf,
        "uIf" => Cmd::UIf,
        "ElseIf" => Cmd::ElseIf,
        "uElseIf" => Cmd::UElseIf,
        "uElse" => Cmd::UElse,
        "ForEach" => Cmd::ForEach,
        "Switch" => Cmd::Switch,
        "Case" => Cmd::Case,
        "uCase" => Cmd::UCase,
        "Other" => Cmd::Other,
        "Begin" => Cmd::BlockBegin,
        "lIf" => Cmd::OneLine("if"),
        "lElseIf" => Cmd::OneLine("else if"),
        "lElse" => Cmd::OneLine("else"),
        "lFor" => Cmd::OneLine("for"),
        "lForEach" => Cmd::OneLine("foreach"),
        "lForAll" => Cmd::OneLine("forall"),
        "lWhile" => Cmd::OneLine("while"),
        "lCase" => Cmd::OneLine("case"),
        "lOther" => Cmd::OneLine("otherwise"),
        "tcp" => Cmd::Tcp,
        "tcc" => Cmd::Tcc,
        "SetKwFunction" => Cmd::SetKwFunction,
        "SetKwProg" => Cmd::SetKwProg,
        "SetKwInOut" | "SetKwInput" => Cmd::SetKwInOut,
        "SetKw" => Cmd::SetKw,
        "SetKwData" => Cmd::SetKwData,
        "SetKwBlock" => Cmd::SetKwBlock,
        "LinesNumbered" => Cmd::LinesNumbered,
        "LinesNotNumbered" => Cmd::LinesNotNumbered,
        "SetAlgoLined" | "SetAlgoVlined" | "SetAlgoNoLine" | "SetAlgoLongEnd"
        | "SetAlgoShortEnd" | "SetAlgoNoEnd" => Cmd::Style,
        "Indp" => Cmd::Indp,
        "Indm" => Cmd::Indm,
        _ => return None,
    })
}

/// LaTeX's size and font declarations, which pseudocode.js reads; here they
/// change nothing (the app's text styles hold), and are not shown.
const IGNORED: &[&str] = &[
    "tiny",
    "scriptsize",
    "footnotesize",
    "small",
    "normalsize",
    "large",
    "Large",
    "LARGE",
    "huge",
    "Huge",
    "HUGE",
    "rmfamily",
    "sffamily",
    "ttfamily",
    "upshape",
    "itshape",
    "slshape",
    "scshape",
    "bfseries",
    "mdseries",
    "lfseries",
    "noindent",
];

const SMALL_CAPS: &str = "<span style=\"font-variant:small-caps\">";

struct Line {
    level: usize,
    shift: usize,
    /// A statement, nested at `level` (not `Require:` and the like).
    statement: bool,
    /// A statement with a number (not after `\LinesNotNumbered`).
    numbered: bool,
    /// 0-based line of the code it starts on.
    source_line: usize,
    html: String,
    /// Made by `\STATE` and nothing written on it yet: a `\RETURN` or
    /// `\PRINT` goes on it (algpseudocode writes `\State \Return x`).
    bare_state: bool,
}

struct Parser<'a> {
    src: &'a str,
    pos: usize,
    /// Where the text being read ends (the end of a command's argument).
    end: usize,
    math_on: bool,
    math: Vec<String>,
    lines: Vec<Line>,
    caption: Option<(String, usize)>,
    /// Open blocks with the level of their first line.
    stack: Vec<(Frame, usize)>,
    level: usize,
    /// A byte offset and its line (see `source_line`).
    counted: (usize, usize),
    /// The last line takes the text that follows (algorithm2e's `\;` and
    /// blocks in braces end it: text after them starts a line).
    open: bool,
    /// Blocks in braces being read, one inside the other.
    bodies: usize,
    /// The open blocks that are not the innermost braces' own: these are not
    /// closed in them.
    outer: usize,
    /// Lines made now get numbers (`\LinesNotNumbered` turns them off).
    numbering: bool,
    style: Style,
    /// The feet of vertical lines (`vlined`): the line (from 1) each is
    /// under, and the level of its block.
    feet: Vec<(usize, usize)>,
    /// Levels lines are moved in by with `\Indp`.
    shift: usize,
    macros: HashMap<String, Macro>,
    /// Bytes of defined commands' text put in so far: past `MAX_HTML` no
    /// more is, and the block is an error.
    expanded: usize,
    /// For a closing mark and the end of the text it was looked for in, the
    /// offsets from which a search for it found none. Each unclosed `\(` or
    /// `$` would otherwise search to the end again: a 128 KiB line of `\( `
    /// took 5.3 s (release build); a search stops on such an offset, so the
    /// bytes are searched once.
    no_close: HashMap<(&'static str, usize), std::collections::HashSet<usize>>,
    /// Bytes looked at by math searches (for the tests).
    math_scanned: usize,
}

impl<'a> Parser<'a> {
    fn new(src: &'a str, math: bool, style: Style) -> Self {
        Parser {
            src,
            pos: 0,
            end: src.len(),
            math_on: math,
            math: Vec::new(),
            lines: Vec::new(),
            caption: None,
            stack: Vec::new(),
            level: 0,
            counted: (0, 0),
            open: false,
            bodies: 0,
            outer: 0,
            numbering: true,
            style,
            feet: Vec::new(),
            shift: 0,
            macros: HashMap::new(),
            expanded: 0,
            no_close: HashMap::new(),
            math_scanned: 0,
        }
    }

    fn peek(&self) -> Option<char> {
        self.src[self.pos..self.end].chars().next()
    }

    /// The 0-based line of byte `at`, counted on from the last one asked
    /// for (lines are made in order).
    fn source_line(&mut self, at: usize) -> usize {
        let (from, line) = if at >= self.counted.0 {
            self.counted
        } else {
            (0, 0)
        };
        let line = line
            + self.src.as_bytes()[from..at]
                .iter()
                .filter(|&&c| c == b'\n')
                .count();
        self.counted = (at, line);
        line
    }

    /// After a `\`: the command's name (letters, or one other character),
    /// moving past it; empty at the end of the text.
    fn command_name(&mut self) -> &'a str {
        let start = self.pos;
        let rest = &self.src[start..self.end];
        let letters = rest.bytes().take_while(u8::is_ascii_alphabetic).count();
        let len = if letters > 0 {
            letters
        } else {
            rest.chars().next().map_or(0, char::len_utf8)
        };
        self.pos += len;
        &self.src[start..start + len]
    }

    fn skip_spaces(&mut self) {
        while let Some(c) = self.peek() {
            if c == '%' {
                self.skip_comment();
            } else if c.is_whitespace() {
                self.pos += c.len_utf8();
            } else {
                break;
            }
        }
    }

    /// From a `%` to the end of its line.
    fn skip_comment(&mut self) {
        let rest = &self.src[self.pos..self.end];
        self.pos += rest.find('\n').map_or(rest.len(), |n| n + 1);
    }

    /// The text inside the `{...}` that follows (after spaces), moving past
    /// it; `None`, moving nowhere, if no brace follows. Braces left open take
    /// the rest of the text.
    fn group(&mut self) -> Option<(usize, usize)> {
        let back = self.pos;
        self.skip_spaces();
        if self.peek() != Some('{') {
            self.pos = back;
            return None;
        }
        Some(self.braces())
    }

    /// At a `{`: its contents, moving past the matching `}`.
    fn braces(&mut self) -> (usize, usize) {
        let bytes = self.src.as_bytes();
        let start = self.pos + 1;
        let mut depth = 1usize;
        let mut i = start;
        while i < self.end {
            match bytes[i] {
                b'\\' => i += 1,
                b'{' => depth += 1,
                b'}' => {
                    depth -= 1;
                    if depth == 0 {
                        self.pos = i + 1;
                        return (start, i);
                    }
                }
                _ => {}
            }
            i += 1;
        }
        self.pos = self.end;
        (start, self.end)
    }

    /// Skips a `[...]` that follows (an environment's options).
    fn skip_options(&mut self) {
        let back = self.pos;
        self.skip_spaces();
        if self.peek() == Some('[') {
            let rest = &self.src[self.pos..self.end];
            self.pos += rest.find(']').map_or(rest.len(), |n| n + 1);
        } else {
            self.pos = back;
        }
    }

    /// The argument that follows, rendered; empty if there is none.
    fn argument(&mut self, depth: usize) -> String {
        match self.group() {
            Some((a, b)) => self.inline(a, b, depth),
            None => String::new(),
        }
    }

    /// Text from `a` to `b`, rendered.
    fn inline(&mut self, a: usize, b: usize, depth: usize) -> String {
        let (pos, end) = (self.pos, self.end);
        self.pos = a;
        self.end = b;
        let mut out = String::new();
        if depth > MAX_GROUP_DEPTH {
            escape_into(&mut out, &self.src[a..b]);
        } else {
            while self.pos < self.end {
                self.inline_item(&mut out, depth);
            }
        }
        self.pos = pos;
        self.end = end;
        out
    }

    /// One piece of a line's text at `pos`, rendered onto `out`.
    fn inline_item(&mut self, out: &mut String, depth: usize) {
        let Some(c) = self.peek() else {
            return;
        };
        match c {
            '\\' => {
                self.pos += 1;
                let name = self.command_name();
                self.inline_command(name, out, depth);
            }
            '{' => {
                let (a, b) = self.braces();
                let inner = self.inline(a, b, depth + 1);
                out.push_str(&inner);
            }
            '%' => self.skip_comment(),
            '~' => {
                self.pos += 1;
                out.push_str("&nbsp;");
            }
            '$' if self.math_on => {
                // $...$ or $$...$$, both inline here.
                let fence = if self.src[self.pos..self.end].starts_with("$$") {
                    "$$"
                } else {
                    "$"
                };
                self.math(fence, fence, out);
            }
            c if c.is_whitespace() => {
                self.pos += c.len_utf8();
                space(out);
            }
            c => {
                self.pos += c.len_utf8();
                escape_into(out, c.encode_utf8(&mut [0; 4]));
            }
        }
    }

    /// Math from `open` (at `pos`) to `close`, as a `vn-math` picture; if it
    /// is not closed, the opening shows as text.
    fn math(&mut self, open: &str, close: &'static str, out: &mut String) {
        let from = self.pos + open.len();
        let bytes = self.src.as_bytes();
        let mut i = from;
        // (Bytes: a `\\` may stand before a character of several.)
        let close_bytes = close.as_bytes();
        let dead = self.no_close.entry((close, self.end)).or_default();
        let mut seen = Vec::new();
        while i < self.end && !dead.contains(&i) {
            self.math_scanned += 1;
            let here = bytes[i..self.end].starts_with(close_bytes);
            if bytes[i] == b'\\' && !here {
                seen.push(i);
                i += 2;
                continue;
            }
            if here {
                let tex = self.src[from..i].trim();
                let _ = write!(out, "<img src=\"vn-math:{}\" />", self.math.len());
                self.math.push(tex.to_string());
                self.pos = i + close.len();
                return;
            }
            seen.push(i);
            i += 1;
        }
        // The search goes the same way from every offset it passed, so none
        // of them leads to a close either.
        dead.extend(seen);
        escape_into(out, open);
        self.pos = from;
    }

    /// A command in a line's text (`name` read, `pos` after it).
    fn inline_command(&mut self, name: &str, out: &mut String, depth: usize) {
        let keyword = |out: &mut String, word: &str| {
            let _ = write!(out, "<b>{word}</b>");
        };
        if let Some(m) = self.macros.get(name).cloned() {
            self.expanded += match &m {
                Macro::Function(t) | Macro::Keyword(t) | Macro::Data(t) | Macro::InOut(t) => {
                    t.len()
                }
                Macro::Prog { text, .. } => text.len(),
                Macro::Block { begin, .. } => begin.len(),
            };
            if self.expanded > MAX_HTML {
                return;
            }
            match m {
                Macro::Function(text) => {
                    let _ = write!(out, "<tt>{text}</tt>");
                    if let Some((a, b)) = self.group() {
                        let args = self.inline(a, b, depth + 1);
                        let _ = write!(out, "({args})");
                    }
                }
                Macro::Keyword(text) => keyword(out, &text),
                Macro::Data(text) => out.push_str(&text),
                Macro::InOut(text) => {
                    let _ = write!(out, "<b>{text}:</b> ");
                }
                Macro::Prog { text, .. } => keyword(out, &text),
                Macro::Block { begin, .. } => keyword(out, &begin),
            }
            return;
        }
        if self.setting(name) {
            return;
        }
        match name {
            "" => out.push('\\'),
            "\\" => out.push_str("<br />"),
            "{" | "}" | "$" | "&" | "#" | "%" | "_" => escape_into(out, name),
            " " | "\n" | "," | ";" | ":" | "!" => space(out),
            "(" if self.math_on => {
                self.pos -= 2;
                self.math("\\(", "\\)", out);
            }
            "AND" => keyword(out, "and"),
            "OR" => keyword(out, "or"),
            "XOR" => keyword(out, "xor"),
            "NOT" => keyword(out, "not"),
            "TO" => keyword(out, "to"),
            "DOWNTO" => keyword(out, "downto"),
            "TRUE" => keyword(out, "true"),
            "FALSE" => keyword(out, "false"),
            "KwTo" => keyword(out, "to"),
            "KwDownto" => keyword(out, "downto"),
            "KwTrue" => keyword(out, "true"),
            "KwFalse" => keyword(out, "false"),
            "KwAnd" => keyword(out, "and"),
            "KwOr" => keyword(out, "or"),
            "KwNot" => keyword(out, "not"),
            "tcp" | "tcc" => {
                let text = self.comment(name == "tcc", depth + 1);
                space(out);
                out.push_str(&text);
            }
            "COMMENT" | "Comment" => {
                let text = self.argument(depth + 1);
                space(out);
                let _ = write!(out, "<tt>// {text}</tt>");
            }
            "CALL" | "Call" => {
                let function = self.argument(depth + 1);
                let args = self.argument(depth + 1);
                let _ = write!(out, "{SMALL_CAPS}{function}</span>({args})");
            }
            "textbf" => self.wrap(out, "<b>", "</b>", depth),
            "textit" | "emph" | "textsl" => self.wrap(out, "<i>", "</i>", depth),
            "texttt" => self.wrap(out, "<tt>", "</tt>", depth),
            "textsc" => self.wrap(out, SMALL_CAPS, "</span>", depth),
            "FuncSty" | "CommentSty" => self.wrap(out, "<tt>", "</tt>", depth),
            "ArgSty" => self.wrap(out, "<i>", "</i>", depth),
            "KwSty" => self.wrap(out, "<b>", "</b>", depth),
            "DataSty" | "FuncArgSty" | "ProcArgSty" | "TitleSty" | "FuncSf" | "FuncSF"
            | "ProcNameSty" => {
                self.wrap(out, "", "", depth)
            }
            "textrm" | "textsf" | "textnormal" | "textup" | "textmd" | "textlf" | "uppercase"
            | "lowercase" | "mbox" | "text" => self.wrap(out, "", "", depth),
            "label" => {
                self.group();
            }
            _ if IGNORED.contains(&name) => {}
            _ => {
                // Unknown: shown as written, with the arguments that follow it.
                out.push('\\');
                escape_into(out, name);
                while self.peek() == Some('{') {
                    let start = self.pos;
                    self.braces();
                    escape_into(out, &self.src[start..self.pos]);
                }
            }
        }
    }

    /// An algorithm2e setting (see `SETTINGS`): read with its arguments.
    fn setting(&mut self, name: &str) -> bool {
        let Some(&(_, args)) = SETTINGS.iter().find(|(n, _)| *n == name) else {
            return false;
        };
        self.star_and_options();
        for _ in 0..args {
            self.group();
        }
        true
    }

    /// Skips the `*` and `[...]` that may follow an algorithm2e command.
    fn star_and_options(&mut self) {
        if self.peek() == Some('*') {
            self.pos += 1;
        }
        self.skip_options();
    }

    /// After `\tcp` or `\tcc`: its text as a comment (`// text`, or
    /// `/* text */` for `\tcc`).
    fn comment(&mut self, c_style: bool, depth: usize) -> String {
        self.star_and_options();
        let text = self.argument(depth);
        if c_style {
            format!("<tt>/* {text} */</tt>")
        } else {
            format!("<tt>// {text}</tt>")
        }
    }

    /// Whether a `{` follows (after spaces); nothing is read.
    fn brace_follows(&mut self) -> bool {
        let back = self.pos;
        self.skip_spaces();
        let found = self.peek() == Some('{');
        self.pos = back;
        found
    }

    /// algorithm2e's side comment, `(...)` right after a block's command:
    /// its text, rendered (it is usually a `\tcp*`).
    fn side_comment(&mut self) -> String {
        if self.peek() != Some('(') {
            return String::new();
        }
        let text = self.side_comment_text();
        if text.is_empty() {
            text
        } else {
            format!(" {text}")
        }
    }

    fn side_comment_text(&mut self) -> String {
        let bytes = self.src.as_bytes();
        let start = self.pos + 1;
        let (mut parens, mut braces) = (1usize, 0usize);
        let mut i = start;
        while i < self.end {
            match bytes[i] {
                b'\\' => i += 1,
                b'{' => braces += 1,
                b'}' => braces = braces.saturating_sub(1),
                b'(' if braces == 0 => parens += 1,
                b')' if braces == 0 => {
                    parens -= 1;
                    if parens == 0 {
                        break;
                    }
                }
                _ => {}
            }
            i += 1;
        }
        let close = i.min(self.end);
        self.pos = (close + 1).min(self.end);
        self.inline(start, close, 1)
    }

    /// The raw text of the argument that follows (a defined command's name).
    fn raw_argument(&mut self) -> &'a str {
        match self.group() {
            Some((a, b)) => self.src[a..b].trim().trim_start_matches('\\'),
            None => "",
        }
    }

    /// The argument that follows, rendered, with a space before it if it
    /// starts with one (`\SetKwProg`'s ` is`).
    fn spaced_argument(&mut self) -> String {
        match self.group() {
            Some((a, b)) => {
                let text = self.inline(a, b, 1);
                if self.src[a..b].starts_with(char::is_whitespace) && !text.is_empty() {
                    format!(" {text}")
                } else {
                    text
                }
            }
            None => String::new(),
        }
    }

    fn define(&mut self, name: &str, value: Macro) {
        let size = match &value {
            Macro::Function(t) | Macro::Keyword(t) | Macro::Data(t) | Macro::InOut(t) => t.len(),
            Macro::Prog { text, after, end } => text.len() + after.len() + end.len(),
            Macro::Block { begin, end } => begin.len() + end.len(),
        };
        if !name.is_empty() && size <= MAX_MACRO {
            self.macros.insert(name.to_string(), value);
        }
    }

    /// The lines in the braces at `body`, one level deeper than the line
    /// before them; blocks opened in them and not closed end with them.
    fn body(&mut self, (a, b): (usize, usize)) -> Result<(), String> {
        if self.bodies + self.stack.len() >= MAX_DEPTH {
            return Err(format!("blocks nested more than {MAX_DEPTH} deep"));
        }
        let (pos, end, level, frames) = (self.pos, self.end, self.level, self.stack.len());
        let (shift, outer) = (self.shift, self.outer);
        self.outer = frames;
        self.bodies += 1;
        self.pos = a;
        self.end = b;
        self.level = level + 1;
        self.open = false;
        let result = self.run();
        self.bodies -= 1;
        self.pos = pos;
        self.end = end;
        self.level = level;
        self.shift = shift;
        self.outer = outer;
        self.stack.truncate(frames);
        self.open = false;
        result
    }

    /// An algorithm2e block: `head`, the lines of the braces that follow (if
    /// any), and `end` (none: no end line).
    fn braced(&mut self, at: usize, head: String, end: Option<String>) -> Result<(), String> {
        let level = self.level;
        self.new_line(at, level, true, head)?;
        let close = match self.group() {
            Some(body) => {
                self.body(body)?;
                body.1
            }
            None => self.pos,
        };
        if let Some(end) = end {
            match self.style.end {
                End::None => {}
                // A foot of the vertical line stands for it.
                _ if self.style.lines == Lines::Vlined => {
                    if self.lines.last().is_some_and(|l| l.level > level) {
                        self.feet.push((self.lines.len(), level));
                    }
                }
                End::Long => self.new_line(close, level, true, end)?,
                // Its first word (of plain text).
                End::Short => {
                    let text = end.trim_start_matches("<b>").trim_end_matches("</b>");
                    let word = match text.trim().split_once(' ') {
                        Some((word, _)) if !text.contains('<') => word,
                        _ => text.trim(),
                    };
                    self.new_line(close, level, true, format!("<b>{word}</b>"))?;
                }
            }
        }
        self.open = false;
        Ok(())
    }

    /// A line of algorithm2e's own made by a defined command, `name` read.
    fn macro_line(&mut self, m: Macro, at: usize) -> Result<(), String> {
        let k = |word: &str| format!("<b>{word}</b>");
        match m {
            Macro::InOut(text) => {
                let rest = self.argument(0);
                self.new_line(at, 0, false, format!("{} {rest}", k(&format!("{text}:"))))?;
                self.open = false;
            }
            Macro::Prog { text, after, end } => {
                let comment = self.side_comment();
                let name = self.argument(0);
                let head = format!(
                    "{} {name}{}{comment}",
                    k(&text),
                    if after.is_empty() {
                        String::new()
                    } else {
                        k(&after)
                    }
                );
                let end = (!end.is_empty()).then(|| k(&end));
                self.braced(at, head, end)?;
            }
            Macro::Block { begin, end } => {
                let comment = self.side_comment();
                let end = (!end.is_empty()).then(|| k(&end));
                self.braced(at, format!("{}{comment}", k(&begin)), end)?;
            }
            Macro::Function(_) | Macro::Keyword(_) | Macro::Data(_) => unreachable!(),
        }
        Ok(())
    }

    /// The argument that follows as a block's condition: in italics.
    fn condition(&mut self) -> String {
        let text = self.argument(0);
        if text.is_empty() {
            text
        } else {
            format!("<i>{text}</i>")
        }
    }

    fn wrap(&mut self, out: &mut String, open: &str, close: &str, depth: usize) {
        let text = self.argument(depth + 1);
        out.push_str(open);
        out.push_str(&text);
        out.push_str(close);
    }

    fn run(&mut self) -> Result<(), String> {
        while self.pos < self.end {
            match self.peek() {
                Some('\\') => {
                    let start = self.pos;
                    self.pos += 1;
                    let name = self.command_name();
                    let defined = self.macros.get(name).cloned();
                    match (defined, line_command(name)) {
                        (
                            Some(m @ (Macro::InOut(_) | Macro::Prog { .. } | Macro::Block { .. })),
                            _,
                        ) => self.macro_line(m, start)?,
                        (None, Some(cmd)) => self.line_command(cmd, name, start)?,
                        // Settings make no line.
                        (None, None) if IGNORED.contains(&name) || self.setting(name) => {}
                        _ => {
                            self.pos = start;
                            self.text_onto_line()?;
                        }
                    }
                }
                Some('%') => self.skip_comment(),
                Some(c) if c.is_whitespace() => {
                    self.pos += c.len_utf8();
                    if let Some(line) = self.lines.last_mut().filter(|_| self.open) {
                        space(&mut line.html);
                    }
                }
                _ => self.text_onto_line()?,
            }
        }
        Ok(())
    }

    /// Text outside any command goes on the last line, or starts one if
    /// there is none or it is ended (`\;`).
    fn text_onto_line(&mut self) -> Result<(), String> {
        if self.lines.is_empty() || !self.open {
            self.new_line(self.pos, self.level, true, String::new())?;
        }
        let mut html = std::mem::take(&mut self.lines.last_mut().unwrap().html);
        self.inline_item(&mut html, 0);
        let line = self.lines.last_mut().unwrap();
        if line.bare_state && !html.trim().is_empty() {
            line.bare_state = false;
        }
        line.html = html;
        Ok(())
    }

    fn new_line(
        &mut self,
        at: usize,
        level: usize,
        numbered: bool,
        html: String,
    ) -> Result<(), String> {
        if self.lines.len() >= MAX_LINES {
            return Err(format!("more than {MAX_LINES} lines"));
        }
        let source_line = self.source_line(at);
        self.lines.push(Line {
            level,
            shift: self.shift,
            statement: numbered,
            numbered: numbered && self.numbering,
            source_line,
            html,
            bare_state: false,
        });
        self.open = true;
        Ok(())
    }

    /// A line that opens a block: the lines after it go one level deeper.
    fn open(&mut self, at: usize, frame: Frame, html: String) -> Result<(), String> {
        if self.bodies + self.stack.len() >= MAX_DEPTH {
            return Err(format!("blocks nested more than {MAX_DEPTH} deep"));
        }
        self.new_line(at, self.level, true, html)?;
        self.stack.push((frame, self.level));
        self.level += 1;
        Ok(())
    }

    /// The innermost open `frame` that may be closed here.
    fn innermost(&self, frame: Frame) -> Option<usize> {
        let own = &self.stack[self.outer.min(self.stack.len())..];
        let k = own.iter().rposition(|&(f, _)| f == frame)?;
        Some(self.outer + k)
    }

    /// A line that closes the innermost open `frame` (and the blocks still
    /// open in it), at its level; one closing nothing stays where it is.
    fn close(&mut self, at: usize, frame: Frame, html: String) -> Result<(), String> {
        if let Some(k) = self.innermost(frame) {
            self.level = self.stack[k].1;
            self.stack.truncate(k);
        }
        self.new_line(at, self.level, true, html)
    }

    /// A line between the parts of an `\IF` (`\ELSE`), at the `\IF`'s level.
    fn middle(&mut self, at: usize, html: String) -> Result<(), String> {
        if let Some(k) = self.innermost(Frame::If) {
            self.stack.truncate(k + 1);
            let level = self.stack[k].1;
            self.level = level + 1;
            return self.new_line(at, level, true, html);
        }
        self.new_line(at, self.level, true, html)
    }

    /// A command that makes lines, `name` (its spelling) read.
    fn line_command(&mut self, cmd: Cmd, name: &str, at: usize) -> Result<(), String> {
        let k = |word: &str| format!("<b>{word}</b>");
        // algorithm2e spells its commands in mixed case: those may hold
        // their lines in braces (pseudocode.js's capitals never do).
        let mixed = name.bytes().skip(1).any(|c| c.is_ascii_lowercase());
        match cmd {
            Cmd::Begin => {
                self.group();
                self.skip_options();
            }
            Cmd::End => {
                self.group();
            }
            Cmd::Caption => {
                let caption = self.argument(0);
                self.caption = Some((caption, self.source_line(at)));
            }
            Cmd::Label => {
                self.group();
            }
            Cmd::State => {
                self.new_line(at, self.level, true, String::new())?;
                self.lines.last_mut().unwrap().bare_state = true;
            }
            Cmd::Return | Cmd::Print => {
                let mut word = k(if cmd == Cmd::Return {
                    "return"
                } else {
                    "print"
                });
                // algorithm2e's \Return{x}, \KwRet{x}.
                if self.brace_follows() {
                    let value = self.argument(0);
                    word = format!("{word} {value}");
                }
                match self.lines.last_mut() {
                    Some(line) if line.bare_state => {
                        line.html = word;
                        line.bare_state = false;
                    }
                    _ => self.new_line(at, self.level, true, word)?,
                }
            }
            Cmd::Require | Cmd::Ensure | Cmd::Input | Cmd::Output => {
                let word = match cmd {
                    Cmd::Require => "Require:",
                    Cmd::Ensure => "Ensure:",
                    Cmd::Input => "Input:",
                    _ => "Output:",
                };
                self.new_line(at, 0, false, k(word))?;
            }
            Cmd::KwIn | Cmd::KwOut | Cmd::KwData | Cmd::KwResult => {
                let word = match cmd {
                    Cmd::KwIn => "Input:",
                    Cmd::KwOut => "Output:",
                    Cmd::KwData => "Data:",
                    _ => "Result:",
                };
                let text = self.argument(0);
                self.new_line(at, 0, false, format!("{} {text}", k(word)))?;
                self.open = false;
            }
            Cmd::If | Cmd::ElseIf | Cmd::UIf | Cmd::UElseIf => {
                let comment = if mixed {
                    self.side_comment()
                } else {
                    String::new()
                };
                let cond = self.condition();
                let word = if matches!(cmd, Cmd::If | Cmd::UIf) {
                    "if"
                } else {
                    "else if"
                };
                let head = format!("{} {cond} {}{comment}", k(word), k("then"));
                if matches!(cmd, Cmd::UIf | Cmd::UElseIf) {
                    self.braced(at, head, None)?;
                } else if mixed && self.brace_follows() {
                    self.braced(at, head, Some(k("end if")))?;
                } else if cmd == Cmd::If {
                    self.open(at, Frame::If, head)?;
                } else {
                    self.middle(at, head)?;
                }
            }
            Cmd::ElsIf => {
                let cond = self.condition();
                self.middle(at, format!("{} {cond} {}", k("else if"), k("then")))?;
            }
            Cmd::Else | Cmd::UElse => {
                let comment = if mixed {
                    self.side_comment()
                } else {
                    String::new()
                };
                let head = format!("{}{comment}", k("else"));
                if cmd == Cmd::UElse {
                    self.braced(at, head, None)?;
                } else if mixed && self.brace_follows() {
                    self.braced(at, head, Some(k("end if")))?;
                } else {
                    self.middle(at, head)?;
                }
            }
            Cmd::EIf => {
                let comment = self.side_comment();
                let cond = self.condition();
                let level = self.level;
                self.braced(
                    at,
                    format!("{} {cond} {}{comment}", k("if"), k("then")),
                    None,
                )?;
                let at_else = self.pos;
                self.braced(at_else, k("else"), Some(k("end if")))?;
                self.level = level;
            }
            Cmd::ForEach => {
                let comment = self.side_comment();
                let cond = self.condition();
                let head = format!("{} {cond} {}{comment}", k("foreach"), k("do"));
                if self.brace_follows() {
                    self.braced(at, head, Some(k("end foreach")))?;
                } else {
                    self.open(at, Frame::For, head)?;
                }
            }
            Cmd::Switch | Cmd::Case | Cmd::UCase => {
                let comment = self.side_comment();
                let value = self.condition();
                let (word, end) = match cmd {
                    Cmd::Switch => ("switch", Some(k("end switch"))),
                    Cmd::Case => ("case", Some(k("end case"))),
                    _ => ("case", None),
                };
                self.braced(at, format!("{} {value} {}{comment}", k(word), k("do")), end)?;
            }
            Cmd::Other => {
                let comment = self.side_comment();
                self.braced(at, format!("{} {}{comment}", k("otherwise"), k("do")), Some(k("end")))?;
            }
            Cmd::BlockBegin => {
                let comment = self.side_comment();
                self.braced(at, format!("{}{comment}", k("begin")), Some(k("end")))?;
            }
            Cmd::OneLine(word) => {
                // \lIf{cond}{statement}: one line; \lElse{statement}.
                let cond = if matches!(word, "else" | "otherwise") {
                    None
                } else {
                    Some(self.condition())
                };
                let statement = self.argument(0);
                let after = match word {
                    "if" | "else if" => " <b>then</b>",
                    "else" => "",
                    _ => " <b>do</b>",
                };
                let head = match cond {
                    Some(cond) => format!("{} {cond}{after} {statement}", k(word)),
                    None => format!("{}{after} {statement}", k(word)),
                };
                self.new_line(at, self.level, true, head)?;
                self.open = false;
            }
            Cmd::Semicolon => self.open = false,
            Cmd::Tcp | Cmd::Tcc => {
                let side = self.peek() == Some('*');
                let text = self.comment(cmd == Cmd::Tcc, 1);
                // A side comment (\tcp*) ends the statement before it, also
                // one already ended with \; as papers write it.
                match self.lines.last_mut() {
                    Some(line) if side => {
                        space(&mut line.html);
                        line.html.push_str(&text);
                    }
                    _ => {
                        // (LaTeX does not number a comment's own line.)
                        self.new_line(at, self.level, true, text)?;
                        self.lines.last_mut().unwrap().numbered = false;
                    }
                }
                self.open = false;
            }
            Cmd::SetKwFunction | Cmd::SetKw | Cmd::SetKwData | Cmd::SetKwInOut => {
                let name = self.raw_argument();
                let text = self.argument(1);
                let value = match cmd {
                    Cmd::SetKwFunction => Macro::Function(text),
                    Cmd::SetKw => Macro::Keyword(text),
                    Cmd::SetKwData => Macro::Data(text),
                    _ => Macro::InOut(text),
                };
                self.define(name, value);
            }
            Cmd::SetKwProg => {
                let name = self.raw_argument();
                let text = self.argument(1);
                let after = self.spaced_argument();
                let end = self.argument(1);
                self.define(name, Macro::Prog { text, after, end });
            }
            Cmd::SetKwBlock => {
                let name = self.raw_argument();
                let begin = self.argument(1);
                let end = self.argument(1);
                self.define(name, Macro::Block { begin, end });
            }
            Cmd::LinesNumbered => self.numbering = true,
            Cmd::LinesNotNumbered => self.numbering = false,
            Cmd::Style => self.style.set(name),
            Cmd::Indp => self.shift = (self.shift + 1).min(MAX_DEPTH),
            Cmd::Indm => self.shift = self.shift.saturating_sub(1),
            Cmd::EndIf => self.close(at, Frame::If, k("end if"))?,
            Cmd::For | Cmd::ForAll => {
                let comment = if mixed {
                    self.side_comment()
                } else {
                    String::new()
                };
                let cond = self.condition();
                // (`for all` is algpseudocode's, `forall` algorithm2e's.)
                let braced = mixed && self.brace_follows();
                let (word, end) = match (cmd, braced) {
                    (Cmd::For, _) => ("for", "end for"),
                    (_, false) => ("for all", "end for"),
                    (_, true) => ("forall", "end forall"),
                };
                let head = format!("{} {cond} {}{comment}", k(word), k("do"));
                if braced {
                    self.braced(at, head, Some(k(end)))?;
                } else {
                    self.open(at, Frame::For, head)?;
                }
            }
            Cmd::EndFor => self.close(at, Frame::For, k("end for"))?,
            Cmd::While => {
                let comment = if mixed {
                    self.side_comment()
                } else {
                    String::new()
                };
                let cond = self.condition();
                let head = format!("{} {cond} {}{comment}", k("while"), k("do"));
                if mixed && self.brace_follows() {
                    self.braced(at, head, Some(k("end while")))?;
                } else {
                    self.open(at, Frame::While, head)?;
                }
            }
            Cmd::EndWhile => self.close(at, Frame::While, k("end while"))?,
            // algorithm2e's \Repeat{until}{lines}, right after the name.
            Cmd::Repeat if mixed && matches!(self.peek(), Some('{' | '(')) => {
                let comment = self.side_comment();
                let until = self.condition();
                let level = self.level;
                self.new_line(at, level, true, format!("{}{comment}", k("repeat")))?;
                let close = match self.group() {
                    Some(body) => {
                        self.body(body)?;
                        body.1
                    }
                    None => self.pos,
                };
                self.new_line(close, level, true, format!("{} {until}", k("until")))?;
                self.open = false;
            }
            Cmd::Repeat => self.open(at, Frame::Repeat, k("repeat"))?,
            Cmd::Until => {
                let cond = self.condition();
                self.close(at, Frame::Repeat, format!("{} {cond}", k("until")))?;
            }
            Cmd::Procedure | Cmd::Function => {
                let name = self.argument(0);
                let params = self.argument(0);
                let (word, frame) = if cmd == Cmd::Procedure {
                    ("procedure", Frame::Procedure)
                } else {
                    ("function", Frame::Function)
                };
                self.open(
                    at,
                    frame,
                    format!("{} {SMALL_CAPS}{name}</span>({params})", k(word)),
                )?;
            }
            Cmd::EndProcedure => self.close(at, Frame::Procedure, k("end procedure"))?,
            Cmd::EndFunction => self.close(at, Frame::Function, k("end function"))?,
            Cmd::Break => self.new_line(at, self.level, true, k("break"))?,
            Cmd::Continue => self.new_line(at, self.level, true, k("continue"))?,
        }
        Ok(())
    }

    fn finish(self, number: usize, first_line: usize) -> Algorithm {
        let mut html =
            String::with_capacity(64 + self.lines.iter().map(|l| l.html.len() + 64).sum::<usize>());
        // Line markers (see write_line_marker) must go down the block: one
        // that would go back up is left out.
        let mut last_marker = 0;
        let mut marker = |html: &mut String, source_line: usize| {
            let offset = source_line + first_line;
            if offset > last_marker {
                write_line_marker(html, offset);
                last_marker = offset;
            }
        };
        let _ = write!(
            html,
            "<p style=\"-qt-user-state:0; -qt-block-indent:{}\">",
            self.style.lines as u8
        );
        if let Some((_, line)) = &self.caption {
            marker(&mut html, *line);
        }
        let caption = self.caption.as_ref().map_or("", |(c, _)| c.trim());
        let _ = if caption.is_empty() {
            write!(html, "<b>Algorithm {number}</b></p>")
        } else {
            write!(html, "<b>Algorithm {number}:</b> {caption}</p>")
        };
        let mut n = 0;
        for line in &self.lines {
            if line.statement {
                // Without a number: user state 0, which only the title also has.
                n += line.numbered as usize;
                let state = if line.numbered { n } else { 0 };
                let _ = write!(
                    html,
                    "<p style=\"-qt-user-state:{state}; -qt-block-indent:{}",
                    line.level
                );
                if line.shift > 0 {
                    let _ = write!(html, "; text-indent:{}px", line.shift);
                }
                html.push_str("\">");
            } else {
                html.push_str("<p>");
            }
            marker(&mut html, line.source_line);
            let text = line.html.trim_matches(' ');
            // (Qt drops an empty paragraph.)
            html.push_str(if text.is_empty() { "&nbsp;" } else { text });
            html.push_str("</p>");
        }
        if !self.feet.is_empty() {
            html.push_str("<!--feet");
            for (line, level) in &self.feet {
                let _ = write!(html, " {line}:{level}");
            }
            html.push_str("-->");
        }
        Algorithm {
            html,
            math: self.math,
        }
    }
}

/// One space between words: none at the start or after another.
fn space(out: &mut String) {
    if !out.is_empty() && !out.ends_with(' ') {
        out.push(' ');
    }
}

#[cfg(test)]
mod tests;
