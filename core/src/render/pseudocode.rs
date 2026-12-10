//! Fenced `pseudocode` (or `algorithm`) blocks typeset as an algorithm, in
//! the style of pseudocode.js (MIT, https://github.com/SaswatPadhi/pseudocode.js):
//! a title line ("Algorithm N" and the caption) between rules, then numbered
//! lines with bold keywords, indented by their nesting.
//!
//! The input is the LaTeX `algorithmic` subset pseudocode.js reads (`\STATE`,
//! `\IF`, `\FOR`, ...), also in the mixed-case spellings of algpseudocode
//! (`\State`, `\If`, ...), inside `\begin{algorithm}` and
//! `\begin{algorithmic}` or without them. Inline math (`$...$`, `\(...\)`)
//! becomes `vn-math:N` pictures, as in paragraphs.
//!
//! The text is a stranger's: its size and nesting are bounded, a command not
//! known here is shown as it is written, and blocks left open or closed twice
//! are laid out as well as can be. Only a block over the limits, or with
//! nothing to show, is an error (the app then shows the source with it).
//!
//! The HTML is for Qt's rich text, and the app finishes the layout (see
//! `layOutAlgorithm` in BlockRenderer.cpp): the first paragraph is the title,
//! marked `-qt-user-state:0`; each other paragraph is one line, its nesting
//! in `-qt-block-indent` and its number, if it has one, in `-qt-user-state`
//! (lines without one are `Require:` and the like, which pseudocode.js leaves
//! unnumbered). The app draws the rules and the numbers and turns the
//! nesting into margins, all from the body font's size.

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

/// Whether a fenced block with this language (the first word of its info
/// string) is an algorithm.
pub fn is_pseudocode(lang: &str) -> bool {
    lang.eq_ignore_ascii_case("pseudocode") || lang.eq_ignore_ascii_case("algorithm")
}

/// A typeset algorithm: its HTML and the TeX of each `vn-math:N` in it.
#[derive(Debug)]
pub struct Algorithm {
    pub html: String,
    pub math: Vec<String>,
}

/// The algorithm `code` (the block's text, without fences) typeset as
/// "Algorithm `number`"; `math` as the Markdown math setting. Its source lines
/// start on line 1 of the block (the fence is line 0).
pub fn render(code: &str, number: usize, math: bool) -> Result<Algorithm, String> {
    if code.len() > MAX_BYTES {
        return Err(format!("longer than {} KiB", MAX_BYTES / 1024));
    }
    let mut parser = Parser {
        src: code,
        pos: 0,
        end: code.len(),
        math_on: math,
        math: Vec::new(),
        lines: Vec::new(),
        caption: None,
        stack: Vec::new(),
        level: 0,
        counted: (0, 0),
    };
    parser.run()?;
    if parser.lines.is_empty() && parser.caption.is_none() {
        return Err("no algorithm lines (\\STATE, \\IF, ...)".to_string());
    }
    Ok(parser.finish(number))
}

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
}

impl<'a> Parser<'a> {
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
    fn math(&mut self, open: &str, close: &str, out: &mut String) {
        let from = self.pos + open.len();
        let bytes = self.src.as_bytes();
        let mut i = from;
        // (Bytes: a `\\` may stand before a character of several.)
        let close_bytes = close.as_bytes();
        while i < self.end {
            let here = bytes[i..self.end].starts_with(close_bytes);
            if bytes[i] == b'\\' && !here {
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
            i += 1;
        }
        escape_into(out, open);
        self.pos = from;
    }

    /// A command in a line's text (`name` read, `pos` after it).
    fn inline_command(&mut self, name: &str, out: &mut String, depth: usize) {
        let keyword = |out: &mut String, word: &str| {
            let _ = write!(out, "<b>{word}</b>");
        };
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
            "COMMENT" | "Comment" => {
                let text = self.argument(depth + 1);
                space(out);
                out.push_str("// ");
                out.push_str(&text);
            }
            "CALL" | "Call" => {
                let function = self.argument(depth + 1);
                let args = self.argument(depth + 1);
                let _ = write!(out, "{SMALL_CAPS}{function}</span>({args})");
            }
            "textbf" => self.wrap(out, "<b>", "</b>", depth),
            "textit" | "emph" | "textsl" => self.wrap(out, "<i>", "</i>", depth),
            "texttt" => self.wrap(out, "<code>", "</code>", depth),
            "textsc" => self.wrap(out, SMALL_CAPS, "</span>", depth),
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
                    match line_command(name) {
                        Some(cmd) => self.line_command(cmd, start)?,
                        None => {
                            self.pos = start;
                            self.text_onto_line()?;
                        }
                    }
                }
                Some('%') => self.skip_comment(),
                Some(c) if c.is_whitespace() => {
                    self.pos += c.len_utf8();
                    if let Some(line) = self.lines.last_mut() {
                        space(&mut line.html);
                    }
                }
                _ => self.text_onto_line()?,
            }
        }
        Ok(())
    }

    /// Text outside any command goes on the last line (a first line if there
    /// is none yet).
    fn text_onto_line(&mut self) -> Result<(), String> {
        if self.lines.is_empty() {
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
            numbered,
            source_line,
            html,
            bare_state: false,
        });
        Ok(())
    }

    /// A line that opens a block: the lines after it go one level deeper.
    fn open(&mut self, at: usize, frame: Frame, html: String) -> Result<(), String> {
        if self.stack.len() >= MAX_DEPTH {
            return Err(format!("blocks nested more than {MAX_DEPTH} deep"));
        }
        self.new_line(at, self.level, true, html)?;
        self.stack.push((frame, self.level));
        self.level += 1;
        Ok(())
    }

    /// A line that closes the innermost open `frame` (and the blocks still
    /// open in it), at its level; one closing nothing stays where it is.
    fn close(&mut self, at: usize, frame: Frame, html: String) -> Result<(), String> {
        if let Some(k) = self.stack.iter().rposition(|&(f, _)| f == frame) {
            self.level = self.stack[k].1;
            self.stack.truncate(k);
        }
        self.new_line(at, self.level, true, html)
    }

    /// A line between the parts of an `\IF` (`\ELSE`), at the `\IF`'s level.
    fn middle(&mut self, at: usize, html: String) -> Result<(), String> {
        if let Some(k) = self.stack.iter().rposition(|&(f, _)| f == Frame::If) {
            self.stack.truncate(k + 1);
            let level = self.stack[k].1;
            self.level = level + 1;
            return self.new_line(at, level, true, html);
        }
        self.new_line(at, self.level, true, html)
    }

    fn line_command(&mut self, cmd: Cmd, at: usize) -> Result<(), String> {
        let k = |word: &str| format!("<b>{word}</b>");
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
                let word = k(if cmd == Cmd::Return {
                    "return"
                } else {
                    "print"
                });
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
            Cmd::If => {
                let cond = self.argument(0);
                self.open(at, Frame::If, format!("{} {cond} {}", k("if"), k("then")))?;
            }
            Cmd::ElsIf => {
                let cond = self.argument(0);
                self.middle(at, format!("{} {cond} {}", k("else if"), k("then")))?;
            }
            Cmd::Else => self.middle(at, k("else"))?,
            Cmd::EndIf => self.close(at, Frame::If, k("end if"))?,
            Cmd::For | Cmd::ForAll => {
                let cond = self.argument(0);
                let word = if cmd == Cmd::For { "for" } else { "for all" };
                self.open(at, Frame::For, format!("{} {cond} {}", k(word), k("do")))?;
            }
            Cmd::EndFor => self.close(at, Frame::For, k("end for"))?,
            Cmd::While => {
                let cond = self.argument(0);
                self.open(
                    at,
                    Frame::While,
                    format!("{} {cond} {}", k("while"), k("do")),
                )?;
            }
            Cmd::EndWhile => self.close(at, Frame::While, k("end while"))?,
            Cmd::Repeat => self.open(at, Frame::Repeat, k("repeat"))?,
            Cmd::Until => {
                let cond = self.argument(0);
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

    fn finish(self, number: usize) -> Algorithm {
        let mut html =
            String::with_capacity(64 + self.lines.iter().map(|l| l.html.len() + 64).sum::<usize>());
        // Line markers (see write_line_marker) must go down the block: one
        // that would go back up is left out.
        let mut last_marker = 0;
        let mut marker = |html: &mut String, source_line: usize| {
            let offset = source_line + 1;
            if offset > last_marker {
                write_line_marker(html, offset);
                last_marker = offset;
            }
        };
        html.push_str("<p style=\"-qt-user-state:0\">");
        if let Some((_, line)) = &self.caption {
            marker(&mut html, *line);
        }
        let _ = write!(html, "<b>Algorithm {number}</b>");
        if let Some((caption, _)) = &self.caption {
            let caption = caption.trim();
            if !caption.is_empty() {
                html.push(' ');
                html.push_str(caption);
            }
        }
        html.push_str("</p>");
        let mut n = 0;
        for line in &self.lines {
            if line.numbered {
                n += 1;
                let _ = write!(
                    html,
                    "<p style=\"-qt-user-state:{n}; -qt-block-indent:{}\">",
                    line.level
                );
            } else {
                html.push_str("<p>");
            }
            marker(&mut html, line.source_line);
            let text = line.html.trim_matches(' ');
            // (Qt drops an empty paragraph.)
            html.push_str(if text.is_empty() { "&nbsp;" } else { text });
            html.push_str("</p>");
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
