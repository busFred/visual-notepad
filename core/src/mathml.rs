//! Formulas as MathML, to paste into Word and other programs that take
//! equations. The RaTeX parser (built already for the formulas of Mermaid
//! diagrams) reads the TeX; it bounds nesting and macro expansion itself.
//!
//! The markup is MathML 3 as Microsoft 365 reads it ("MathML Support in
//! Microsoft 365"), which ignores the widths of spaces, the alignment of
//! columns and all CSS: spaces are characters, and lines aligned at `&` are
//! one-column tables with alignment marks, which Word makes equation arrays
//! of. What has no such form is an error that says so, never a formula with
//! a part missing.

use std::fmt::Write as _;

use ratex_font::symbols::get_symbol;
use ratex_parser::parse_node::{AlignType, AtomFamily, Measurement, Mode, ParseNode, StyleStr};

/// Longer formulas are not converted (the menu waits for the answer).
const MAX_BYTES: usize = 64 * 1024;

/// Characters that say what is applied, or join without a sign.
const APPLY: &str = "\u{2061}";
const NOT: char = '\u{338}';

#[derive(Clone, Copy, PartialEq)]
struct Style {
    /// Display style: limits go over and under large operators.
    display: bool,
    /// `mathvariant` of letters, set by \mathbf and the like.
    variant: Option<&'static str>,
}

/// An element, kept in parts while neighbours may still join it.
struct Element {
    tag: &'static str,
    attributes: String,
    /// Escaped text of a token, or the markup inside.
    content: String,
    /// Letters of one word or digits of one number: joins the same before it.
    joins: bool,
    /// The name of a function: what follows is its argument.
    function: bool,
}

type Result<T> = std::result::Result<T, String>;

pub(crate) fn convert(tex: &str, display: bool) -> Result<String> {
    if tex.len() > MAX_BYTES {
        return Err("it is too long".into());
    }
    // (The caller takes these out. In a table of lines the parser gives them
    // back like the numbers TeX would count, which the app does not show.)
    if tex.match_indices("\\tag").any(|(at, tag)| !tex[at + tag.len()..].starts_with(|c: char| c.is_ascii_alphabetic())) {
        return cannot("a \\tag");
    }
    let nodes = ratex_parser::parse(tex).map_err(|e| plain_error(&e.to_string()))?;
    let body = row(&nodes, Style { display, variant: None })?;
    if body.is_empty() {
        return Err("it is empty".into());
    }
    Ok(format!(
        "<math xmlns=\"http://www.w3.org/1998/Math/MathML\"{}>{body}</math>",
        if display { " display=\"block\"" } else { "" }
    ))
}

/// The parser's message without its own preamble and source excerpt.
fn plain_error(message: &str) -> String {
    let message = message.rsplit("rror: ").next().unwrap_or(message);
    message.lines().next().unwrap_or_default().trim().to_string()
}

fn cannot<T>(what: &str) -> Result<T> {
    Err(what.to_string())
}

fn escape(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for c in text.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            _ => out.push(c),
        }
    }
    out
}

impl Element {
    fn token(tag: &'static str, attributes: String, text: &str) -> Element {
        Element { tag, attributes, content: escape(text), joins: false, function: false }
    }

    fn of(tag: &'static str, attributes: &str, content: String) -> Element {
        Element { tag, attributes: attributes.to_string(), content, joins: false, function: false }
    }

    fn write(&self, out: &mut String) {
        let Element { tag, attributes, content, .. } = self;
        let _ = write!(out, "<{tag}{attributes}>{content}</{tag}>");
    }

    fn markup(&self) -> String {
        let mut out = String::new();
        self.write(&mut out);
        out
    }
}

/// The markup of a list of nodes, one element after the other.
fn row(nodes: &[ParseNode], style: Style) -> Result<String> {
    Ok(elements(nodes, style)?.iter().map(Element::markup).collect())
}

/// The same as exactly one element, for the places that take one.
fn one(nodes: &[ParseNode], style: Style) -> Result<String> {
    let all = elements(nodes, style)?;
    Ok(match all.as_slice() {
        [single] => single.markup(),
        _ => format!("<mrow>{}</mrow>", all.iter().map(Element::markup).collect::<String>()),
    })
}

fn one_of(node: &ParseNode, style: Style) -> Result<String> {
    one(std::slice::from_ref(node), style)
}

fn elements(nodes: &[ParseNode], style: Style) -> Result<Vec<Element>> {
    let mut out: Vec<Element> = Vec::new();
    let mut negated = false;
    let mut nodes = nodes.iter().peekable();
    while let Some(node) = nodes.next() {
        // \not comes as a stroke of its own, before what it crosses out.
        if is_not(node) {
            negated = true;
            continue;
        }
        let mut made = Vec::new();
        element(node, style, &mut made)?;
        for (i, mut item) in made.into_iter().enumerate() {
            if i == 0 && std::mem::take(&mut negated) {
                negate(&mut item)?;
            }
            if item.joins
                && let Some(last) = out.last_mut()
                && last.joins
                && last.tag == item.tag
                && last.attributes == item.attributes
            {
                last.content.push_str(&item.content);
                continue;
            }
            let function = item.function;
            out.push(item);
            if function && nodes.peek().is_some() {
                out.push(Element::token("mo", String::new(), APPLY));
            }
        }
    }
    if negated {
        return cannot("a \\not with nothing after it");
    }
    Ok(out)
}

/// Whether a node is the stroke of \not alone.
fn is_not(node: &ParseNode) -> bool {
    match node {
        ParseNode::HtmlMathMl { mathml, .. } => matches!(mathml.as_slice(), [only] if is_not(only)),
        ParseNode::OrdGroup { body, .. } | ParseNode::MClass { body, .. } => {
            matches!(body.as_slice(), [only] if is_not(only))
        }
        ParseNode::TextOrd { text, .. } | ParseNode::MathOrd { text, .. } | ParseNode::Atom { text, .. } => {
            text.chars().eq([NOT])
        }
        _ => false,
    }
}

fn negate(item: &mut Element) -> Result<()> {
    if !matches!(item.tag, "mo" | "mi" | "mn") {
        return cannot("a \\not over more than a sign");
    }
    // The signs with a character of their own.
    let own = match item.content.as_str() {
        "=" => "≠",
        "&lt;" => "≮",
        "&gt;" => "≯",
        "≤" => "≰",
        "≥" => "≱",
        "∈" => "∉",
        "∋" => "∌",
        "⊂" => "⊄",
        "⊃" => "⊅",
        "⊆" => "⊈",
        "⊇" => "⊉",
        "≡" => "≢",
        "∼" => "≁",
        "≃" => "≄",
        "≅" => "≇",
        "≈" => "≉",
        "∣" => "∤",
        "∥" => "∦",
        "∃" => "∄",
        "→" => "↛",
        "←" => "↚",
        "⇒" => "⇏",
        "⇐" => "⇍",
        "⇔" => "⇎",
        _ => {
            item.content.push(NOT);
            return Ok(());
        }
    };
    item.content = own.to_string();
    Ok(())
}

/// The character (or characters) a symbol's node shows.
fn symbol(text: &str, mode: Mode) -> Result<String> {
    let font_mode = match mode {
        Mode::Math => ratex_font::symbols::Mode::Math,
        Mode::Text => ratex_font::symbols::Mode::Text,
    };
    let shown = match get_symbol(text, font_mode).and_then(|s| s.codepoint) {
        Some(c) => c.to_string(),
        None if text.starts_with('\\') && text.chars().count() > 1 => return cannot(text),
        None => text.to_string(),
    };
    // (Glyphs of the KaTeX fonts that are no characters.)
    if shown.chars().any(|c| ('\u{e000}'..='\u{f8ff}').contains(&c) || c.is_control()) {
        return cannot(text);
    }
    Ok(shown)
}

/// A delimiter's character; none for ".".
fn delimiter(text: &str) -> Result<Option<String>> {
    match text {
        "." | "" => Ok(None),
        "<" | "\\lt" => Ok(Some("⟨".into())),
        ">" | "\\gt" => Ok(Some("⟩".into())),
        _ => symbol(text, Mode::Math).map(|c| Some(bar(c))),
    }
}

/// The bars that fence, not those of "divides" and "parallel", which are
/// what the TeX fonts name them: Word stretches only these.
fn bar(shown: String) -> String {
    match shown.as_str() {
        "∣" => "|".into(),
        "∥" => "‖".into(),
        _ => shown,
    }
}

fn fence(text: &str, attributes: &str) -> Result<String> {
    Ok(delimiter(text)?
        .map(|c| format!("<mo fence=\"true\" stretchy=\"true\"{attributes}>{}</mo>", escape(&c)))
        .unwrap_or_default())
}

/// A letter's `mathvariant` attribute. `upright`: how it stands by itself.
fn variant(style: Style, upright: bool, letter: bool) -> String {
    let named = match style.variant {
        // \boldsymbol keeps what is italic italic.
        Some("boldsymbol") => {
            if upright || !letter {
                Some("bold")
            } else {
                Some("bold-italic")
            }
        }
        Some(name) => Some(name),
        None if upright => Some("normal"),
        None => None,
    };
    named.map(|v| format!(" mathvariant=\"{v}\"")).unwrap_or_default()
}

/// Whether the letters of a \mathrm and the like read as one word.
fn makes_words(style: Style) -> bool {
    matches!(style.variant, Some("normal" | "italic" | "bold" | "sans-serif" | "sans-serif-italic" | "monospace"))
}

fn letter(text: &str, upright: bool, style: Style) -> Element {
    let mut item = Element::token("mi", variant(style, upright, true), text);
    item.joins = makes_words(style) && text.chars().all(char::is_alphabetic);
    item
}

fn operator(text: &str, attributes: &str, style: Style) -> Element {
    let bold = if matches!(style.variant, Some("boldsymbol" | "bold")) { " mathvariant=\"bold\"" } else { "" };
    Element::token("mo", format!("{attributes}{bold}"), text)
}

/// A space as wide as `em`, as characters (Word ignores <mspace>).
fn space(em: f64) -> Result<Option<Element>> {
    if em < -0.4 {
        // (\! and the like only tighten.)
        return cannot("signs moved over each other");
    }
    let mut left = em.min(10.0);
    let mut text = String::new();
    for (width, c) in [
        (1.0, '\u{2003}'),
        (0.5, '\u{2002}'),
        (1.0 / 3.0, '\u{2004}'),
        (0.25, '\u{2005}'),
        (1.0 / 6.0, '\u{2009}'),
        (0.08, '\u{200a}'),
    ] {
        while left >= width - 0.03 {
            text.push(c);
            left -= width;
        }
    }
    Ok((!text.is_empty()).then(|| Element::token("mtext", String::new(), &text)))
}

fn in_em(size: &Measurement) -> f64 {
    let points = match size.unit.as_str() {
        "em" => return size.number,
        "ex" => return size.number * 0.43,
        "mu" => return size.number / 18.0,
        "mm" => 2.845,
        "cm" => 28.45,
        "in" => 72.27,
        "bp" => 1.00375,
        "pc" => 12.0,
        "dd" => 1.07,
        "cc" => 12.84,
        "sp" => 1.0 / 65536.0,
        _ => 1.0,
    };
    size.number * points / 10.0
}

fn styled(style: StyleStr, now: Style) -> (Style, &'static str) {
    let (display, attributes) = match style {
        StyleStr::Display => (true, " displaystyle=\"true\" scriptlevel=\"0\""),
        StyleStr::Text => (false, " displaystyle=\"false\" scriptlevel=\"0\""),
        StyleStr::Script => (false, " displaystyle=\"false\" scriptlevel=\"1\""),
        StyleStr::Scriptscript => (false, " displaystyle=\"false\" scriptlevel=\"2\""),
    };
    (Style { display, ..now }, attributes)
}

fn color(name: &str) -> Result<String> {
    let hex = name.strip_prefix('#').unwrap_or(name);
    let is_hex = hex.bytes().all(|b| b.is_ascii_hexdigit());
    if is_hex && hex.len() == 6 {
        return Ok(format!("#{hex}"));
    }
    if is_hex && hex.len() == 3 {
        return Ok(hex.chars().fold("#".to_string(), |s, c| format!("{s}{c}{c}")));
    }
    if !name.is_empty() && name.bytes().all(|b| b.is_ascii_alphabetic()) {
        return Ok(name.to_ascii_lowercase());
    }
    cannot(&format!("the color {name}"))
}

fn element(node: &ParseNode, style: Style, out: &mut Vec<Element>) -> Result<()> {
    let scripts = Style { display: false, ..style };
    match node {
        _ if node.mode() == Mode::Text && is_character(node) => text(std::slice::from_ref(node), None, style, out)?,
        ParseNode::Atom { family, text, mode, .. } => {
            let mut shown = symbol(text, *mode)?;
            if matches!(family, AtomFamily::Open | AtomFamily::Close) {
                shown = bar(shown);
            }
            let attributes = match family {
                AtomFamily::Open | AtomFamily::Close => " stretchy=\"false\"",
                AtomFamily::Punct => " separator=\"true\"",
                _ => "",
            };
            out.push(operator(&shown, attributes, style));
        }
        ParseNode::MathOrd { text, mode, .. } => out.push(letter(&symbol(text, *mode)?, false, style)),
        ParseNode::TextOrd { text, mode, .. } => {
            let shown = bar(symbol(text, *mode)?);
            if shown.bytes().all(|b| b.is_ascii_digit() || b == b'.') {
                let attributes = if style.variant.is_some() { variant(style, true, false) } else { String::new() };
                let mut item = Element::token("mn", attributes, &shown);
                item.joins = true;
                out.push(item);
            } else if shown.chars().all(char::is_alphabetic) {
                out.push(letter(&shown, true, style));
            } else if shown == "′" || matches!(shown.as_str(), "|" | "‖" | "/") {
                let attributes = if shown == "/" || shown == "′" { "" } else { " stretchy=\"false\"" };
                out.push(operator(&shown, attributes, style));
            } else {
                // ∞, ∂, ∅ and the like.
                out.push(Element::token("mi", variant(style, true, false), &shown));
            }
        }
        ParseNode::OpToken { text, mode, .. } => out.push(operator(&symbol(text, *mode)?, "", style)),
        ParseNode::SpacingNode { text, .. } => {
            if !matches!(text.as_str(), "\\nobreak" | "\\allowbreak") {
                out.push(Element::token("mtext", String::new(), "\u{a0}"));
            }
        }
        ParseNode::Kern { dimension, .. } => out.extend(space(in_em(dimension))?),
        ParseNode::OrdGroup { body, .. } => {
            let mut inside = elements(body, style)?;
            if inside.len() == 1 {
                let mut single = inside.remove(0);
                single.joins = false; // ({1} next to 2 is not 12.)
                out.push(single);
            } else {
                out.push(Element::of("mrow", "", inside.iter().map(Element::markup).collect()));
            }
        }
        ParseNode::SupSub { base, sup, sub, .. } => {
            out.push(sup_sub(base.as_deref(), sup.as_deref(), sub.as_deref(), style)?)
        }
        ParseNode::GenFrac { numer, denom, has_bar_line, left_delim, right_delim, bar_size, .. } => {
            let line = match (has_bar_line, bar_size) {
                (false, _) => " linethickness=\"0\"".to_string(),
                (true, Some(size)) if in_em(size) <= 0.0 => " linethickness=\"0\"".to_string(),
                (true, Some(size)) => format!(" linethickness=\"{:.3}em\"", in_em(size)),
                (true, None) => String::new(),
            };
            let inside = format!("{}{}", one_of(numer, scripts)?, one_of(denom, scripts)?);
            let fraction = Element::of("mfrac", &line, inside);
            let open = fence(left_delim.as_deref().unwrap_or_default(), "")?;
            let close = fence(right_delim.as_deref().unwrap_or_default(), "")?;
            if open.is_empty() && close.is_empty() {
                out.push(fraction);
            } else {
                out.push(Element::of("mrow", "", format!("{open}{}{close}", fraction.markup())));
            }
        }
        ParseNode::Sqrt { body, index, .. } => out.push(match index {
            Some(index) => {
                Element::of("mroot", "", format!("{}{}", one_of(body, style)?, one_of(index, scripts)?))
            }
            None => Element::of("msqrt", "", one_of(body, style)?),
        }),
        ParseNode::Accent { label, base, is_stretchy, .. } => {
            let Some(mark) = accent(label) else {
                return cannot(label);
            };
            let stretchy = is_stretchy.unwrap_or(false);
            out.push(Element::of(
                "mover",
                " accent=\"true\"",
                format!("{}<mo stretchy=\"{stretchy}\">{mark}</mo>", one_of(base, style)?),
            ));
        }
        ParseNode::AccentUnder { label, base, .. } => {
            let mark = match label.as_str() {
                "\\underleftarrow" => "←",
                "\\underrightarrow" => "→",
                "\\underleftrightarrow" => "↔",
                "\\utilde" => "~",
                "\\undergroup" => "⏝",
                _ => return cannot(label),
            };
            out.push(Element::of(
                "munder",
                " accentunder=\"true\"",
                format!("{}<mo stretchy=\"true\">{mark}</mo>", one_of(base, style)?),
            ));
        }
        ParseNode::Overline { body, .. } => {
            out.push(Element::of("mover", "", format!("{}<mo stretchy=\"true\">¯</mo>", one_of(body, style)?)))
        }
        ParseNode::Underline { body, .. } => {
            out.push(Element::of("munder", "", format!("{}<mo stretchy=\"true\">_</mo>", one_of(body, style)?)))
        }
        ParseNode::HorizBrace { .. } => out.push(brace(node, style)?),
        ParseNode::Op { name, body, symbol: is_symbol, .. } => match (name, body) {
            (Some(name), _) if *is_symbol => out.push(operator(&symbol(name, Mode::Math)?, "", style)),
            (Some(name), _) => {
                let mut item = Element::token("mi", String::new(), name.trim_start_matches('\\'));
                item.function = true;
                out.push(item);
            }
            (None, Some(body)) => out.push(Element::of("mrow", "", row(body, style)?)),
            (None, None) => return cannot("an operator without a sign"),
        },
        ParseNode::OperatorName { body, .. } => {
            let mut name = String::new();
            for part in body {
                match part {
                    ParseNode::MathOrd { text, mode, .. }
                    | ParseNode::TextOrd { text, mode, .. }
                    | ParseNode::Atom { text, mode, .. } => name.push_str(&match symbol(text, *mode)?.as_str() {
                        "−" => "-".to_string(), // (A hyphen in a name.)
                        "∗" => "*".to_string(),
                        other => other.to_string(),
                    }),
                    ParseNode::Kern { .. } | ParseNode::SpacingNode { .. } => name.push('\u{2009}'),
                    _ => return cannot("\\operatorname with more than letters"),
                }
            }
            let attributes = if name.chars().count() == 1 { " mathvariant=\"normal\"".into() } else { String::new() };
            let mut item = Element::token("mi", attributes, &name);
            item.function = true;
            out.push(item);
        }
        ParseNode::Font { font, body, .. } => {
            let named = match font.as_str() {
                "mathrm" => "normal",
                "mathit" => "italic",
                "mathbf" => "bold",
                "mathbb" => "double-struck",
                "mathcal" | "mathscr" => "script",
                "mathfrak" => "fraktur",
                "mathsf" => "sans-serif",
                "mathsfit" => "sans-serif-italic",
                "mathtt" => "monospace",
                "boldsymbol" => "boldsymbol",
                "mathnormal" => return element(body, Style { variant: None, ..style }, out),
                other => return cannot(&format!("\\{other}")),
            };
            // (A font in \boldsymbol, or that in a font: both, where there is such.)
            let both = match (style.variant, named) {
                (Some("boldsymbol" | "bold"), "script") | (Some("script"), "boldsymbol") => "bold-script",
                (Some("boldsymbol" | "bold"), "fraktur") | (Some("fraktur"), "boldsymbol") => "bold-fraktur",
                (Some("boldsymbol" | "bold"), "sans-serif") | (Some("sans-serif"), "boldsymbol") => "bold-sans-serif",
                (Some("boldsymbol"), "normal") | (Some("normal"), "boldsymbol") => "bold",
                _ => named,
            };
            element(body, Style { variant: Some(both), ..style }, out)?;
        }
        ParseNode::Text { body, font, .. } => text(body, font.as_deref(), style, out)?,
        ParseNode::HBox { body, .. } => text(body, None, style, out)?,
        ParseNode::Verb { body, .. } => out.push(Element::token(
            "mtext",
            " mathvariant=\"monospace\"".into(),
            &body.replace(' ', "\u{a0}"),
        )),
        ParseNode::Color { color: name, body, .. } => {
            let attributes = format!(" mathcolor=\"{}\"", color(name)?);
            out.push(Element::of("mstyle", &attributes, row(body, style)?));
        }
        ParseNode::Styling { style: to, body, .. } => {
            let (inside, attributes) = styled(*to, style);
            out.push(Element::of("mstyle", attributes, row(body, inside)?));
        }
        ParseNode::Sizing { size, body, .. } => {
            const SIZES: [&str; 11] =
                ["0.5", "0.6", "0.7", "0.8", "0.9", "1", "1.2", "1.44", "1.728", "2.074", "2.488"];
            let Some(size) = SIZES.get(usize::from(*size).wrapping_sub(1)) else {
                return cannot("a size of text");
            };
            out.push(Element::of("mstyle", &format!(" mathsize=\"{size}em\""), row(body, style)?));
        }
        ParseNode::DelimSizing { size, mclass, delim, .. } => {
            const SIZES: [&str; 4] = ["1.2", "1.8", "2.4", "3"];
            let size = SIZES[usize::from(*size).clamp(1, 4) - 1];
            let Some(shown) = delimiter(delim)? else {
                return Ok(());
            };
            let fence = mclass == "mopen" || mclass == "mclose";
            out.push(Element::token(
                "mo",
                format!(" fence=\"{fence}\" stretchy=\"true\" minsize=\"{size}em\" maxsize=\"{size}em\""),
                &shown,
            ));
        }
        ParseNode::LeftRight { body, left, right, .. } => {
            let inside = format!("{}{}{}", fence(left, "")?, row(body, style)?, fence(right, "")?);
            out.push(Element::of("mrow", "", inside));
        }
        ParseNode::Middle { delim, .. } => {
            if let Some(shown) = delimiter(delim)? {
                out.push(Element::token("mo", " fence=\"true\" stretchy=\"true\"".into(), &shown));
            }
        }
        // Only room, which Word gives by itself, or nothing to see.
        ParseNode::VPhantom { .. } | ParseNode::NoNumber { .. } => {}
        ParseNode::Rule { width, height, .. } => {
            if in_em(width) > 0.0 && in_em(height) > 0.0 {
                return cannot("\\rule");
            }
        }
        ParseNode::Phantom { body, .. } => out.push(Element::of("mphantom", "", row(body, style)?)),
        ParseNode::Smash { body, .. } | ParseNode::VCenter { body, .. } => element(body, style, out)?,
        ParseNode::MClass { mclass, body, .. } => {
            let mut inside = elements(body, style)?;
            if let [single] = inside.as_mut_slice() {
                // A letter made an operator (\mathrel{R}) gets its spacing.
                if matches!(mclass.as_str(), "mrel" | "mbin") && single.tag == "mi" {
                    single.tag = "mo";
                }
                single.joins = false;
                out.append(&mut inside);
            } else {
                out.push(Element::of("mrow", "", inside.iter().map(Element::markup).collect()));
            }
        }
        ParseNode::HtmlMathMl { mathml, .. } => out.append(&mut elements(mathml, style)?),
        ParseNode::MathChoice { display, text, .. } => {
            out.append(&mut elements(if style.display { display } else { text }, style)?)
        }
        ParseNode::Pmb { body, .. } => out.append(&mut elements(body, Style { variant: Some("boldsymbol"), ..style })?),
        ParseNode::Href { body, .. } => out.append(&mut elements(body, style)?),
        ParseNode::XArrow { label, body, below, .. } => {
            let arrow = match label.as_str() {
                "\\xleftarrow" => "←",
                "\\xrightarrow" => "→",
                "\\xLeftarrow" => "⇐",
                "\\xRightarrow" => "⇒",
                "\\xleftrightarrow" => "↔",
                "\\xLeftrightarrow" => "⇔",
                "\\xhookleftarrow" => "↩",
                "\\xhookrightarrow" => "↪",
                "\\xmapsto" => "↦",
                "\\xrightharpoondown" => "⇁",
                "\\xrightharpoonup" => "⇀",
                "\\xleftharpoondown" => "↽",
                "\\xleftharpoonup" => "↼",
                "\\xrightleftharpoons" => "⇌",
                "\\xleftrightharpoons" => "⇋",
                "\\xlongequal" => "=",
                "\\xtwoheadrightarrow" => "↠",
                "\\xtwoheadleftarrow" => "↞",
                _ => return cannot(label),
            };
            let arrow = format!("<mo stretchy=\"true\">{arrow}</mo>");
            let above = one_of(body, scripts)?;
            out.push(match below {
                Some(below) => Element::of("munderover", "", format!("{arrow}{}{above}", one_of(below, scripts)?)),
                None => Element::of("mover", "", format!("{arrow}{above}")),
            });
        }
        ParseNode::Enclose { label, body, background_color, .. } => {
            let notation = match label.as_str() {
                "\\fbox" | "\\boxed" => "box",
                "\\cancel" => "updiagonalstrike",
                "\\bcancel" => "downdiagonalstrike",
                "\\xcancel" => "updiagonalstrike downdiagonalstrike",
                "\\sout" => "horizontalstrike",
                "\\colorbox" => {
                    let attributes = format!(" mathbackground=\"{}\"", color(background_color.as_deref().unwrap_or(""))?);
                    out.push(Element::of("mstyle", &attributes, one_of(body, style)?));
                    return Ok(());
                }
                _ => return cannot(label),
            };
            out.push(Element::of("menclose", &format!(" notation=\"{notation}\""), one_of(body, style)?));
        }
        ParseNode::Array { .. } => out.push(array(node, style)?),
        ParseNode::RaiseBox { .. } => return cannot("\\raisebox"),
        ParseNode::Lap { .. } => return cannot("signs moved over each other"),
        ParseNode::IncludeGraphics { .. } => return cannot("a picture"),
        ParseNode::ProofTree { .. } => return cannot("a proof tree"),
        ParseNode::CdArrow { .. } | ParseNode::CdLabel { .. } | ParseNode::CdLabelParent { .. } => {
            return cannot("a commutative diagram");
        }
        other => return cannot(&format!("something of the kind {}", other.type_name())),
    }
    Ok(())
}

fn accent(label: &str) -> Option<&'static str> {
    Some(match label {
        "\\hat" | "\\widehat" | "\\^" => "^",
        "\\tilde" | "\\widetilde" | "\\~" => "~",
        "\\bar" | "\\=" => "¯",
        "\\vec" | "\\overrightarrow" => "→",
        "\\overleftarrow" => "←",
        "\\overleftrightarrow" => "↔",
        "\\Overrightarrow" => "⇒",
        "\\overleftharpoon" => "↼",
        "\\overrightharpoon" => "⇀",
        "\\overgroup" => "⏜",
        "\\dot" | "\\." => "˙",
        "\\ddot" | "\\\"" => "¨",
        "\\dddot" => "\u{20db}",
        "\\ddddot" => "\u{20dc}",
        "\\acute" | "\\'" => "´",
        "\\grave" | "\\`" => "`",
        "\\breve" | "\\u" => "˘",
        "\\check" | "\\widecheck" | "\\v" => "ˇ",
        "\\mathring" | "\\r" => "˚",
        _ => return None,
    })
}

/// \overbrace and the like, without what stands over it.
fn brace(node: &ParseNode, style: Style) -> Result<Element> {
    let ParseNode::HorizBrace { label, base, .. } = node else {
        return cannot("a brace");
    };
    let (tag, mark) = match label.as_str() {
        "\\overbrace" => ("mover", "⏞"),
        "\\underbrace" => ("munder", "⏟"),
        "\\overbracket" => ("mover", "⎴"),
        "\\underbracket" => ("munder", "⎵"),
        _ => return cannot(label),
    };
    Ok(Element::of(tag, "", format!("{}<mo stretchy=\"true\">{mark}</mo>", one_of(base, style)?)))
}

fn sup_sub(
    base: Option<&ParseNode>,
    sup: Option<&ParseNode>,
    sub: Option<&ParseNode>,
    style: Style,
) -> Result<Element> {
    // Where the scripts go: over and under, or beside.
    let over_under = match base {
        Some(ParseNode::Op { limits, always_handle_sup_sub, .. }) => {
            *limits && (style.display || always_handle_sup_sub.unwrap_or(false))
        }
        Some(ParseNode::OperatorName { limits, always_handle_sup_sub, .. }) => {
            *always_handle_sup_sub && (style.display || *limits)
        }
        Some(ParseNode::HorizBrace { is_over, .. }) => {
            if (*is_over && sub.is_some()) || (!*is_over && sup.is_some()) {
                return cannot("a brace with a script on its other side");
            }
            true
        }
        _ => false,
    };
    let scripts = Style { display: false, ..style };
    let mut function = false;
    let base = match base {
        Some(base) => {
            let made = elements(std::slice::from_ref(base), style)?;
            function = matches!(made.as_slice(), [only] if only.function);
            match made.as_slice() {
                [single] => single.markup(),
                _ => format!("<mrow>{}</mrow>", made.iter().map(Element::markup).collect::<String>()),
            }
        }
        None => "<mrow></mrow>".to_string(),
    };
    let sup = sup.map(|node| primes(node, scripts).map_or_else(|| one_of(node, scripts), Ok)).transpose()?;
    let sub = sub.map(|node| one_of(node, scripts)).transpose()?;
    let (tag, content) = match (sub, sup, over_under) {
        (Some(sub), Some(sup), false) => ("msubsup", format!("{base}{sub}{sup}")),
        (Some(sub), Some(sup), true) => ("munderover", format!("{base}{sub}{sup}")),
        (Some(sub), None, false) => ("msub", format!("{base}{sub}")),
        (Some(sub), None, true) => ("munder", format!("{base}{sub}")),
        (None, Some(sup), false) => ("msup", format!("{base}{sup}")),
        (None, Some(sup), true) => ("mover", format!("{base}{sup}")),
        (None, None, _) => ("mrow", base),
    };
    let mut made = Element::of(tag, "", content);
    made.function = function;
    Ok(made)
}

/// f'' as one sign, as Word writes it.
fn primes(node: &ParseNode, _style: Style) -> Option<String> {
    let ParseNode::OrdGroup { body, .. } = node else {
        return None;
    };
    let all = body.iter().all(|n| matches!(n, ParseNode::TextOrd { text, .. } if text == "\\prime"));
    let sign = match (all, body.len()) {
        (true, 1) => "′",
        (true, 2) => "″",
        (true, 3) => "‴",
        (true, 4) => "⁗",
        _ => return None,
    };
    Some(format!("<mo>{sign}</mo>"))
}

/// Whether a node of text is a character of it (not math inside it).
fn is_character(node: &ParseNode) -> bool {
    matches!(
        node,
        ParseNode::TextOrd { .. } | ParseNode::MathOrd { .. } | ParseNode::Atom { .. } | ParseNode::SpacingNode { .. }
    )
}

/// The words of \text and the like; math in them is math again.
fn text(nodes: &[ParseNode], font: Option<&str>, style: Style, out: &mut Vec<Element>) -> Result<()> {
    let attributes = match font {
        None | Some("\\text" | "\\textrm" | "\\textnormal" | "\\textup" | "\\textmd") => "",
        Some("\\textbf") => " mathvariant=\"bold\"",
        Some("\\textit" | "\\emph" | "\\textsl") => " mathvariant=\"italic\"",
        Some("\\textsf") => " mathvariant=\"sans-serif\"",
        Some("\\texttt") => " mathvariant=\"monospace\"",
        Some(other) => return cannot(other),
    };
    let mut words = String::new();
    let flush = |words: &mut String, out: &mut Vec<Element>| {
        if !words.is_empty() {
            let mut item = Element::token("mtext", attributes.to_string(), words);
            item.joins = true;
            // (Words beside each other are one text again.)
            if let Some(last) = out.last_mut()
                && last.joins
                && last.tag == item.tag
                && last.attributes == item.attributes
            {
                last.content.push_str(&item.content);
            } else {
                out.push(item);
            }
            words.clear();
        }
    };
    for node in nodes {
        match node {
            ParseNode::SpacingNode { text, .. } => {
                // (Spaces at the ends of an element would be dropped.)
                if !matches!(text.as_str(), "\\nobreak" | "\\allowbreak") {
                    words.push('\u{a0}');
                }
            }
            _ if node.mode() == Mode::Text && is_character(node) => {
                let (ParseNode::TextOrd { text, .. } | ParseNode::MathOrd { text, .. } | ParseNode::Atom { text, .. }) =
                    node
                else {
                    continue;
                };
                words.push_str(&symbol(text, Mode::Text)?.replace(' ', "\u{a0}"));
            }
            ParseNode::OrdGroup { body, mode: Mode::Text, .. } => {
                flush(&mut words, out);
                text(body, font, style, out)?;
            }
            ParseNode::Accent { label, base, mode: Mode::Text, .. } => {
                let mark = match label.as_str() {
                    "\\'" => '\u{301}',
                    "\\`" => '\u{300}',
                    "\\^" => '\u{302}',
                    "\\~" => '\u{303}',
                    "\\=" => '\u{304}',
                    "\\u" => '\u{306}',
                    "\\." => '\u{307}',
                    "\\\"" => '\u{308}',
                    "\\r" => '\u{30a}',
                    "\\H" => '\u{30b}',
                    "\\v" => '\u{30c}',
                    "\\c" => '\u{327}',
                    _ => return cannot(label),
                };
                let mut inside = Vec::new();
                text(std::slice::from_ref(base), font, style, &mut inside)?;
                let [only] = inside.as_slice() else {
                    return cannot(label);
                };
                if only.tag != "mtext" || only.content.chars().count() != 1 {
                    return cannot(label);
                }
                words.push_str(&only.content);
                words.push(mark);
            }
            _ => {
                flush(&mut words, out);
                element(node, Style { variant: None, ..style }, out)?;
            }
        }
    }
    flush(&mut words, out);
    Ok(())
}

fn array(node: &ParseNode, style: Style) -> Result<Element> {
    let ParseNode::Array { body, hlines_before_row, cols, col_separation_type, is_cd, .. } = node else {
        return cannot("a table");
    };
    if is_cd.unwrap_or(false) || col_separation_type.as_deref() == Some("CD") {
        return cannot("a commutative diagram");
    }
    let cols = cols.as_deref().unwrap_or_default();
    if hlines_before_row.iter().any(|lines| !lines.is_empty())
        || cols.iter().any(|col| matches!(col.align_type, AlignType::Separator))
    {
        return cannot("lines between the rows or columns of a table");
    }
    // (An empty row after the last \\ is none.)
    let mut rows: Vec<&[ParseNode]> = body.iter().map(Vec::as_slice).collect();
    while rows.len() > 1 && rows.last().is_some_and(|cells| cells.iter().all(is_empty)) {
        rows.pop();
    }
    let kind = col_separation_type.as_deref();
    let left = !cols.is_empty() && cols.iter().all(|col| col.align.as_deref() == Some("l"));
    let across = rows.iter().map(|cells| cells.len()).max().unwrap_or(0);
    let mut out = String::new();
    // Lines aligned at their `&`: Word knows them by the marks. A mark is
    // where lines meet, a group is the gap to the next such place; the first
    // group is understood. The columns of cases meet at their left ends.
    let aligned = matches!(kind, Some("align" | "alignat" | "split"));
    if aligned || (left && across > 1) {
        for cells in rows {
            out.push_str("<mtr><mtd>");
            for (i, cell) in cells.iter().enumerate() {
                let marks = match (aligned, i) {
                    (true, 0) => "",
                    (true, i) if i % 2 == 1 => "<malignmark/>",
                    (true, _) => "<maligngroup/>",
                    (false, 0) => "<malignmark/>",
                    (false, _) => "<maligngroup/><malignmark/>",
                };
                out.push_str(marks);
                out.push_str(&row(std::slice::from_ref(cell), style)?);
            }
            out.push_str("</mtd></mtr>");
        }
        return Ok(Element::of("mtable", " displaystyle=\"true\" columnalign=\"left\"", out));
    }
    for cells in rows {
        out.push_str("<mtr>");
        for cell in cells {
            let _ = write!(out, "<mtd>{}</mtd>", row(std::slice::from_ref(cell), style)?);
        }
        out.push_str("</mtr>");
    }
    let aligns: Vec<&str> = cols
        .iter()
        .map(|col| match col.align.as_deref() {
            Some("l") => "left",
            Some("r") => "right",
            _ => "center",
        })
        .collect();
    let attributes = if aligns.iter().any(|a| *a != "center") {
        format!(" columnalign=\"{}\"", aligns.join(" "))
    } else {
        String::new()
    };
    Ok(Element::of("mtable", &attributes, out))
}

fn is_empty(node: &ParseNode) -> bool {
    match node {
        ParseNode::OrdGroup { body, .. } | ParseNode::Styling { body, .. } => body.iter().all(is_empty),
        _ => false,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The markup inside <math>.
    fn inside(tex: &str) -> String {
        let markup = convert(tex, true).unwrap_or_else(|e| panic!("{tex}: {e}"));
        let start = "<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\">";
        markup.strip_prefix(start).and_then(|m| m.strip_suffix("</math>")).expect(tex).to_string()
    }

    /// What stands in the elements, without the marks that show nothing.
    fn shown(markup: &str) -> String {
        let mut out = String::new();
        let mut tag = false;
        for c in markup.chars() {
            match c {
                '<' => tag = true,
                '>' => tag = false,
                '\u{2061}' => {}
                c if !tag => out.push(if c.is_whitespace() { ' ' } else { c }),
                _ => {}
            }
        }
        out.replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&")
    }

    /// Every element that is opened is closed, in order, and those that take
    /// a certain number of elements have it.
    fn check_structure(markup: &str) {
        let mut open: Vec<(String, usize)> = Vec::new();
        let mut rest = markup;
        while let Some(at) = rest.find('<') {
            let end = at + rest[at..].find('>').expect("a tag that ends");
            let tag = &rest[at + 1..end];
            rest = &rest[end + 1..];
            if let Some(name) = tag.strip_prefix('/') {
                let (opened, children) = open.pop().expect("an open element");
                assert_eq!(opened, name, "{markup}");
                let wanted = match name {
                    "mfrac" | "mroot" | "msub" | "msup" | "munder" | "mover" => Some(2),
                    "msubsup" | "munderover" => Some(3),
                    _ => None,
                };
                assert!(wanted.is_none_or(|n| n == children), "{name} with {children} parts: {markup}");
                continue;
            }
            if let Some((_, children)) = open.last_mut() {
                *children += 1;
            }
            if !tag.ends_with('/') {
                open.push((tag.split(' ').next().unwrap_or_default().to_string(), 0));
            }
        }
        assert!(open.is_empty(), "{markup}");
    }

    #[test]
    fn formulas_keep_every_sign_in_order() {
        // What is read in each, in MathML's order (a base, under, over).
        let formulas = [
            (r"\frac{a+b}{c-d}", "a+bc−d"),
            (r"\dfrac{1}{1+\tfrac{x}{2}}", "11+x2"),
            (r"\sqrt{x^2+1}", "x2+1"),
            (r"\sqrt[3]{x}", "x3"),
            (r"\sum_{i=0}^{n} i^2", "∑i=0ni2"),
            (r"\int_0^\infty e^{-x^2}\,dx", "∫0∞e−x2 dx"),
            (r"\oint_C \mathbf{F}\cdot d\mathbf{r}", "∮CF⋅dr"),
            (r"\prod_{k=1}^{N} (1+a_k)", "∏k=1N(1+ak)"),
            (r"\lim_{x\to 0}\frac{\sin x}{x}=1", "limx→0sinxx=1"),
            (r"\begin{pmatrix} a & b \\ c & d \end{pmatrix}", "(abcd)"),
            (r"\begin{vmatrix} a & b \\ c & d \end{vmatrix}", "|abcd|"),
            (r"\begin{cases} x & x>0 \\ -x & \text{otherwise} \end{cases}", "{xx>0−xotherwise"),
            (r"\begin{aligned} a &= b+c \\ &= d \end{aligned}", "a=b+c=d"),
            (r"\begin{align} a &= b \\ c &= d \end{align}", "a=bc=d"),
            (r"\begin{array}{lr} a & b \\ c & d \end{array}", "abcd"),
            (r"\text{speed of light } c \text{ in vacuum}", "speed of light c in vacuum"),
            (r"\hat{x}+\bar{y}+\vec{v}+\dot{a}+\ddot{b}+\tilde{n}", "x^+y¯+v→+a˙+b¨+n~"),
            (r"\widehat{ABC}+\overline{AB}+\underline{x}", "ABC^+AB¯+x_"),
            (r"\mathbb{R}\mathcal{L}\mathfrak{g}\mathsf{S}", "RLgS"),
            (r"\boldsymbol{\alpha}+\mathbf{x}", "α+x"),
            (r"\left( \frac{a}{b} \right]", "(ab]"),
            (r"\left\{ x \middle| x>0 \right\}", "{x|x>0}"),
            (r"\left. \frac{dy}{dx} \right|_{x=0}", "dydx|x=0"),
            (r"\lVert x \rVert + |y| + a \mid b", "‖x‖+|y|+a∣b"),
            (r"\binom{n}{k}", "(nk)"),
            (r"x_i^2 + x'' + f'(x)", "xi2+x″+f′(x)"),
            (r"\operatorname{rank}(A) + \operatorname*{argmax}_x f", "rank(A)+argmaxxf"),
            (r"a \neq b \leq c \approx d \in E \notin G", "a≠b≤c≈d∈E∉G"),
            (r"\overbrace{a+b}^{n} + \underbrace{c+d}_{m}", "a+b⏞n+c+d⏟m"),
            (r"\xrightarrow[b]{a}", "→ba"),
            (r"\cancel{x} + \boxed{y}", "x+y"),
            (r"\iint_D \iiint_V \nabla\times\vec{E}", "∬D∭V∇×E→"),
            (r"\lfloor x \rfloor \langle u,v\rangle", "⌊x⌋⟨u,v⟩"),
            (r"\sum_{\substack{i<n \\ j<m}} a_{ij}", "∑i<nj<maij"),
            (r"a \stackrel{!}{=} b \underset{b}{=}", "a=!b=b"),
            (r"\alpha\beta\Gamma\Omega\varepsilon", "αβΓΩε"),
            (r"1{,}000.5 + 3.14", "1,000.5+3.14"),
            (r"a \bmod b \pmod{n}", "a mod b (mod n)"),
            (r"\ce{H2O}", "H2O"),
            (r"{a \over b} + {n \choose k}", "ab+(nk)"),
            (r"x \mapsto y \iff w", "x↦y ⟺ w"),
            (r"50\% \& \$ \# a<b>c", "50%&$#a<b>c"),
            (r"\textbf{bold} \text{with $x^2$ in}", "boldwith x2 in"),
            (r"\def\norm#1{\left\lVert #1\right\rVert}\norm{x} \le 1", "‖x‖≤1"),
        ];
        for (tex, expected) in formulas {
            for display in [true, false] {
                let markup = convert(tex, display).unwrap_or_else(|e| panic!("{tex}: {e}"));
                check_structure(&markup);
                if display {
                    assert_eq!(shown(&markup), expected, "{tex}: {markup}");
                }
            }
        }
    }

    #[test]
    fn structure_is_what_word_reads() {
        assert_eq!(inside(r"\frac{1}{x}"), "<mfrac><mn>1</mn><mi>x</mi></mfrac>");
        assert_eq!(inside("12.5a"), "<mn>12.5</mn><mi>a</mi>");
        // Limits over and under only in display math.
        assert!(convert(r"\sum_a^b", true).unwrap().contains("<munderover>"));
        assert!(convert(r"\sum_a^b", false).unwrap().contains("<msubsup>"));
        assert!(!convert("x", false).unwrap().contains("display="));
        // Lines aligned at `&`: one cell a line, with a mark where they meet.
        let lines = inside(r"\begin{aligned} a &= b \\ c &= d \end{aligned}");
        assert_eq!(lines.matches("<mtd>").count(), 2);
        assert_eq!(lines.matches("<malignmark/>").count(), 2);
        assert_eq!(inside(r"\color{red} x"), "<mstyle mathcolor=\"red\"><mi>x</mi></mstyle>");
        assert_eq!(inside(r"\not= \not\in"), "<mo>≠</mo><mo>∉</mo>");
        assert_eq!(inside(r"a<b"), "<mi>a</mi><mo>&lt;</mo><mi>b</mi>");
    }

    #[test]
    fn what_cannot_be_written_is_an_error() {
        for tex in [
            "",
            r"\unknowncmd{x}",
            r"\frac{1",
            r"\begin{array}{l|r} a & b \\ c & d \end{array}",
            r"\begin{array}{cc} a & b \\ \hline c & d \end{array}",
            r"\raisebox{2pt}{x}",
            r"\rule{1em}{2pt}",
            r"\rlap{/}x",
            r"a\hspace{-1em}b",
            r"\begin{CD} A @>a>> B \end{CD}",
            r"\begin{align} a \tag{1} \\ b \tag{2} \end{align}",
            r"\sideset{_1^2}{_3^4}\prod",
        ] {
            let made = convert(tex, true);
            assert!(made.as_ref().is_err_and(|e| !e.is_empty()), "{tex}: {made:?}");
        }
    }

    #[test]
    fn hostile_formulas_end_soon() {
        assert!(convert(&"x".repeat(MAX_BYTES + 1), true).is_err());
        assert!(convert(&"{".repeat(10_000), true).is_err());
        assert!(convert(&format!("{}x{}", "{".repeat(5_000), "}".repeat(5_000)), true).is_err());
        assert!(convert(r"\def\a{\a\a}\a", true).is_err());
        assert!(convert(&format!("{}x{}", r"\sqrt{".repeat(5_000), "}".repeat(5_000)), true).is_err());
    }
}
