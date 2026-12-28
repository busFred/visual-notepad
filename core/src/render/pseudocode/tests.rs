use super::render as render_from;
use super::*;

/// As below a fence.
fn render(code: &str, number: usize, math: bool) -> Result<Algorithm, String> {
    render_from(code, number, math, 1, Style::default())
}

/// One paragraph of the HTML: its number (`-qt-user-state`), nesting
/// (`-qt-block-indent`) and text with the tags taken out.
#[derive(Debug, PartialEq)]
struct Para {
    /// Its number (`-qt-user-state`: 0 for the title; `lines` leaves out
    /// a statement's 0, which shows none).
    number: Option<usize>,
    /// Whether it is a statement (`-qt-user-state` set: 0 without a
    /// number), not `Require:` and the like.
    statement: bool,
    level: usize,
    text: String,
}

fn style_value(style: &str, key: &str) -> Option<usize> {
    let at = style.find(key)? + key.len();
    let digits: String = style[at..]
        .chars()
        .take_while(char::is_ascii_digit)
        .collect();
    digits.parse().ok()
}

fn paras(html: &str) -> Vec<Para> {
    let html = html.split("<!--feet").next().unwrap();
    html.split("</p>")
        .filter(|p| !p.is_empty())
        .map(|p| {
            let p = p.strip_prefix("<p").expect("a paragraph");
            let (attrs, body) = p.split_once('>').unwrap();
            let mut text = String::new();
            let mut in_tag = false;
            for c in body.chars() {
                match c {
                    '<' => in_tag = true,
                    '>' => in_tag = false,
                    c if !in_tag => text.push(c),
                    _ => {}
                }
            }
            Para {
                number: style_value(attrs, "-qt-user-state:"),
                statement: style_value(attrs, "-qt-user-state:").is_some(),
                level: style_value(attrs, "-qt-block-indent:").unwrap_or(0),
                text: text
                    .replace("&nbsp;", "\u{a0}")
                    .replace("&amp;", "&")
                    .replace("&lt;", "<")
                    .replace("&gt;", ">"),
            }
        })
        .collect()
}

fn lines(code: &str) -> Vec<Para> {
    let algorithm = render(code, 1, true).expect("typeset");
    let mut p = paras(&algorithm.html);
    p.remove(0); // The title.
    for line in &mut p {
        line.number = line.number.filter(|&n| n > 0);
    }
    p
}

fn texts(code: &str) -> Vec<(usize, String)> {
    lines(code).into_iter().map(|p| (p.level, p.text)).collect()
}

fn line(level: usize, text: &str) -> (usize, String) {
    (level, text.to_string())
}

#[test]
fn title_with_caption_and_number() {
    let code = "\\begin{algorithm}[H]\n\\caption{Quicksort}\n\\begin{algorithmic}[1]\n\\STATE x\n\\end{algorithmic}\n\\end{algorithm}";
    let a = render(code, 3, true).unwrap();
    let p = paras(&a.html);
    assert_eq!(p[0].number, Some(0));
    assert_eq!(p[0].text, "Algorithm 3: Quicksort");
    assert!(a.html.contains("<b>Algorithm 3:</b>"));
    assert_eq!(p.len(), 2);
    assert_eq!(
        p[1],
        Para {
            number: Some(1),
            statement: true,
            level: 0,
            text: "x".into()
        }
    );
}

#[test]
fn title_without_caption_or_environments() {
    let a = render("\\STATE x", 2, true).unwrap();
    assert_eq!(paras(&a.html)[0].text, "Algorithm 2");
    // A bare algorithmic environment as well.
    let b = render(
        "\\begin{algorithmic}\n\\STATE x\n\\end{algorithmic}",
        1,
        true,
    )
    .unwrap();
    assert_eq!(paras(&b.html).len(), 2);
}

#[test]
fn statements() {
    assert_eq!(
        texts("\\STATE a\n\\RETURN b\n\\PRINT c\n\\BREAK\n\\CONTINUE"),
        vec![
            line(0, "a"),
            line(0, "return b"),
            line(0, "print c"),
            line(0, "break"),
            line(0, "continue")
        ]
    );
    // Keywords are bold.
    let a = render("\\RETURN b", 1, true).unwrap();
    assert!(a.html.contains("<b>return</b> b"));
}

#[test]
fn conditionals_nest() {
    let code = "\\IF{$p < r$}\n\\STATE a\n\\ELSIF{b}\n\\IF{c}\n\\STATE d\n\\ENDIF\n\\ELSE\n\\STATE e\n\\ENDIF\n\\STATE f";
    assert_eq!(
        texts(code),
        vec![
            line(0, "if  then"),
            line(1, "a"),
            line(0, "else if b then"),
            line(1, "if c then"),
            line(2, "d"),
            line(1, "end if"),
            line(0, "else"),
            line(1, "e"),
            line(0, "end if"),
            line(0, "f"),
        ]
    );
    // pseudocode.js's \ELIF too.
    assert_eq!(
        texts("\\IF{a}\\ELIF{b}\\ENDIF")[1],
        line(0, "else if b then")
    );
}

#[test]
fn loops() {
    let code = "\\FOR{$i$ \\TO $n$}\n\\FORALL{x}\n\\WHILE{y \\AND \\NOT z}\n\\REPEAT\n\\STATE s\n\\UNTIL{\\TRUE \\OR \\FALSE}\n\\ENDWHILE\n\\ENDFOR\n\\ENDFOR";
    assert_eq!(
        texts(code),
        vec![
            line(0, "for  to  do"),
            line(1, "for all x do"),
            line(2, "while y and not z do"),
            line(3, "repeat"),
            line(4, "s"),
            line(3, "until true or false"),
            line(2, "end while"),
            line(1, "end for"),
            line(0, "end for"),
        ]
    );
    assert_eq!(
        texts("\\FOR{i = n \\DOWNTO 1}\\ENDFOR")[0],
        line(0, "for i = n downto 1 do")
    );
}

#[test]
fn procedures_and_calls() {
    let code = "\\PROCEDURE{Quicksort}{A, p, r}\n\\STATE q = \\CALL{Partition}{A, p, r}\n\\ENDPROCEDURE\n\\FUNCTION{F}{x}\n\\RETURN x\n\\ENDFUNCTION";
    assert_eq!(
        texts(code),
        vec![
            line(0, "procedure Quicksort(A, p, r)"),
            line(1, "q = Partition(A, p, r)"),
            line(0, "end procedure"),
            line(0, "function F(x)"),
            line(1, "return x"),
            line(0, "end function"),
        ]
    );
    // Names in small capitals, as pseudocode.js sets them.
    let a = render(code, 1, true).unwrap();
    assert!(a.html.contains(
        "<b>procedure</b> <span style=\"font-variant:small-caps\">Quicksort</span>(A, p, r)"
    ));
    assert!(
        a.html
            .contains("<span style=\"font-variant:small-caps\">Partition</span>(A, p, r)")
    );
}

#[test]
fn conditions_are_unnumbered() {
    let p = lines("\\REQUIRE $n \\ge 0$\n\\ENSURE y\n\\INPUT a\n\\OUTPUT b\n\\STATE s\n\\STATE t");
    let numbers: Vec<_> = p.iter().map(|p| p.number).collect();
    assert_eq!(numbers, vec![None, None, None, None, Some(1), Some(2)]);
    assert_eq!(p[0].text, "Require: ");
    assert_eq!(p[1].text, "Ensure: y");
    assert_eq!(p[2].text, "Input: a");
    assert_eq!(p[3].text, "Output: b");
}

#[test]
fn comments() {
    assert_eq!(
        texts("\\IF{a} \\COMMENT{why}\n\\STATE b \\COMMENT{note}\n\\ENDIF"),
        vec![
            line(0, "if a then // why"),
            line(1, "b // note"),
            line(0, "end if")
        ]
    );
    // LaTeX comments are dropped; an escaped % is kept.
    assert_eq!(
        texts("% a remark\n\\STATE 50\\% % gone\n"),
        vec![line(0, "50%")]
    );
}

#[test]
fn algpseudocode_spellings() {
    let code = "\\begin{algorithmic}[1]\n\\Require n\n\\Ensure y\n\\Procedure{Euclid}{a,b}\n\\State r\n\\While{r}\\Comment{done if 0}\n\\State a\n\\EndWhile\n\\If{x}\\State y\\ElsIf{z}\\State w\\Else\\State v\\EndIf\n\\For{i}\\EndFor\n\\ForAll{j}\\EndFor\n\\Repeat\\State k\\Until{l}\n\\State \\Return \\Call{F}{b}\n\\EndProcedure\n\\Function{G}{}\\EndFunction\n\\end{algorithmic}";
    assert_eq!(
        texts(code),
        vec![
            line(0, "Require: n"),
            line(0, "Ensure: y"),
            line(0, "procedure Euclid(a,b)"),
            line(1, "r"),
            line(1, "while r do // done if 0"),
            line(2, "a"),
            line(1, "end while"),
            line(1, "if x then"),
            line(2, "y"),
            line(1, "else if z then"),
            line(2, "w"),
            line(1, "else"),
            line(2, "v"),
            line(1, "end if"),
            line(1, "for i do"),
            line(1, "end for"),
            line(1, "for all j do"),
            line(1, "end for"),
            line(1, "repeat"),
            line(2, "k"),
            line(1, "until l"),
            line(1, "return F(b)"),
            line(0, "end procedure"),
            line(0, "function G()"),
            line(0, "end function"),
        ]
    );
    // \State \Return is one line, with the keyword.
    let p = lines("\\State \\Return x");
    assert_eq!(p.len(), 1);
    assert_eq!(p[0].text, "return x");
}

#[test]
fn inline_math() {
    let a = render("\\STATE $x \\gets y$ and \\(z^2\\) cost \\$5", 1, true).unwrap();
    assert_eq!(a.math, vec!["x \\gets y".to_string(), "z^2".to_string()]);
    assert!(
        a.html
            .contains("<img src=\"vn-math:0\" /> and <img src=\"vn-math:1\" /> cost $5")
    );
    // A $ inside math, escaped, does not end it.
    let b = render("\\STATE $a\\$b$", 1, true).unwrap();
    assert_eq!(b.math, vec!["a\\$b".to_string()]);
    // An unclosed $ is text.
    let c = render("\\STATE costs $5", 1, true).unwrap();
    assert!(c.math.is_empty());
    assert!(c.html.contains("costs $5"));
    // Math off (the Markdown setting): dollars are text.
    let d = render("\\STATE $x$", 1, false).unwrap();
    assert!(d.math.is_empty());
    assert!(d.html.contains("$x$"));
}

#[test]
fn text_commands_and_escapes() {
    let a = render(
        "\\STATE \\textbf{b} \\textit{i} \\emph{e} \\texttt{t} \\textsc{s} {\\small g} \\{\\}\\&\\#\\_ a~b <x> \\\\ c",
        1,
        true,
    )
    .unwrap();
    assert!(a.html.contains("<b>b</b> <i>i</i> <i>e</i> <tt>t</tt> <span style=\"font-variant:small-caps\">s</span> g {}&amp;#_ a&nbsp;b &lt;x&gt; <br /> c"), "{}", a.html);
}

#[test]
fn unknown_commands_show_as_written() {
    assert_eq!(
        texts("\\STATE \\foo{x}{y} z \\bar"),
        vec![line(0, "\\foo{x}{y} z \\bar")]
    );
    // A line command inside an argument is text too.
    assert_eq!(texts("\\IF{\\STATE}\\ENDIF")[0], line(0, "if \\STATE then"));
    // Text before any line command starts a line.
    assert_eq!(
        texts("just words\n\\STATE x"),
        vec![line(0, "just words"), line(0, "x")]
    );
}

#[test]
fn unbalanced_blocks() {
    // Left open: the lines stay indented, nothing is added.
    assert_eq!(
        texts("\\IF{a}\n\\STATE b"),
        vec![line(0, "if a then"), line(1, "b")]
    );
    // Closed twice, or never opened: the end stays at the level it is.
    assert_eq!(
        texts("\\IF{a}\\ENDIF\\ENDIF\\STATE c"),
        vec![
            line(0, "if a then"),
            line(0, "end if"),
            line(0, "end if"),
            line(0, "c")
        ]
    );
    assert_eq!(
        texts("\\ELSE\\STATE x"),
        vec![line(0, "else"), line(0, "x")]
    );
    // An end closes the blocks still open inside it.
    assert_eq!(
        texts("\\FOR{i}\\IF{a}\\STATE b\\ENDFOR\\STATE c"),
        vec![
            line(0, "for i do"),
            line(1, "if a then"),
            line(2, "b"),
            line(0, "end for"),
            line(0, "c")
        ]
    );
    // An argument left open takes the rest.
    assert_eq!(
        texts("\\IF{a \\STATE b"),
        vec![line(0, "if a \\STATE b then")]
    );
}

#[test]
fn numbers_and_line_markers() {
    let a = render("\\caption{C}\n\\STATE a\n\n\\STATE b", 1, true).unwrap();
    // The title marks the caption's line, each line its own (after the fence).
    assert!(a.html.starts_with(
        "<p style=\"-qt-user-state:0; -qt-block-indent:0\"><a name=\"vn-line:1\"></a><b>Algorithm 1:</b> C</p>"
    ));
    assert!(a.html.contains(
        "<p style=\"-qt-user-state:1; -qt-block-indent:0\"><a name=\"vn-line:2\"></a>a</p>"
    ));
    assert!(a.html.contains(
        "<p style=\"-qt-user-state:2; -qt-block-indent:0\"><a name=\"vn-line:4\"></a>b</p>"
    ));
    // An empty line keeps its paragraph (Qt drops an empty one).
    assert!(
        render("\\STATE", 1, true)
            .unwrap()
            .html
            .ends_with(">&nbsp;</p>")
    );
}

#[test]
fn hopeless_input_is_an_error() {
    assert!(render("", 1, true).is_err());
    assert!(render("  % only a comment\n", 1, true).is_err());
    assert!(
        render(&"x".repeat(MAX_BYTES + 1), 1, true)
            .unwrap_err()
            .contains("KiB")
    );
    assert!(
        render(&"\\STATE\n".repeat(MAX_LINES + 1), 1, true)
            .unwrap_err()
            .contains("lines")
    );
    assert!(
        render(&"\\IF{a}".repeat(MAX_DEPTH + 1), 1, true)
            .unwrap_err()
            .contains("deep")
    );
    // At the limits it is typeset.
    assert!(render(&"\\IF{a}".repeat(MAX_DEPTH), 1, true).is_ok());
}

#[test]
fn huge_input_is_bounded() {
    // Deep braces show as written past the limit; no stack overflow.
    let deep = format!("\\STATE {}x{}", "{".repeat(20_000), "}".repeat(20_000));
    assert!(render(&deep, 1, true).is_ok());
    let deep_args = format!(
        "\\STATE {}x{}",
        "\\textbf{".repeat(10_000),
        "}".repeat(10_000)
    );
    assert!(render(&deep_args, 1, true).is_ok());
    // Everything unclosed, to the end.
    for code in [
        "\\IF{",
        "$",
        "\\(",
        "{",
        "\\begin{",
        "\\begin{x}[",
        "\\",
        "\\STATE \\",
        "\\CALL{",
    ] {
        let _ = render(code, 1, true);
    }
    // Many lines just under the limits, quickly.
    let code = "\\STATE $x$ \\CALL{F}{y}\n".repeat(MAX_LINES);
    assert!(code.len() <= MAX_BYTES);
    let a = render(&code, 1, true).unwrap();
    assert_eq!(a.math.len(), MAX_LINES);
    // Text that is not ASCII, escaped or not.
    let b = render("\\STATE é\\é $é$ \\(ü\\) ü\\", 1, true).unwrap();
    assert_eq!(b.math, vec!["é".to_string(), "ü".to_string()]);
}

#[test]
fn is_pseudocode_names() {
    assert!(is_pseudocode("pseudocode"));
    assert!(is_pseudocode("Algorithm"));
    assert!(is_pseudocode("pseudo") && is_pseudocode("Pseudo"));
    assert!(!is_pseudocode("algorithmic"));
    assert!(!is_pseudocode("python"));
}

// algorithm2e ---------------------------------------------------------------

#[test]
fn a2e_statements_end_at_semicolons() {
    assert_eq!(
        texts("a\\; b\\;\nc\nd\\;\n\\;e\\;"),
        vec![line(0, "a"), line(0, "b"), line(0, "c d"), line(0, "e")]
    );
    // \Return{x} and \KwRet{x}; and \Return x, as algpseudocode writes it.
    assert_eq!(
        texts("\\Return{x}\\;\\KwRet{y}\\;\\KwRet z\\;"),
        vec![
            line(0, "return x"),
            line(0, "return y"),
            line(0, "return z")
        ]
    );
    // No semicolons are printed (pseudocode.js has none).
    assert!(!lines("x\\;y\\;").iter().any(|p| p.text.contains(';')));
}

#[test]
fn a2e_inputs_are_unnumbered() {
    let p = lines("\\KwIn{$n$}\n\\KwOut{a list}\n\\KwData{d}\\KwResult{r}\nx\\;");
    let shown: Vec<_> = p.iter().map(|p| (p.number, p.text.as_str())).collect();
    assert_eq!(
        shown,
        vec![
            (None, "Input: "),
            (None, "Output: a list"),
            (None, "Data: d"),
            (None, "Result: r"),
            (Some(1), "x")
        ]
    );
}

#[test]
fn a2e_conditionals() {
    assert_eq!(
        texts("\\If{a}{b\\;}c\\;"),
        vec![
            line(0, "if a then"),
            line(1, "b"),
            line(0, "end if"),
            line(0, "c")
        ]
    );
    assert_eq!(
        texts("\\eIf{a}{b\\;}{c\\;}"),
        vec![
            line(0, "if a then"),
            line(1, "b"),
            line(0, "else"),
            line(1, "c"),
            line(0, "end if")
        ]
    );
    assert_eq!(
        texts("\\uIf{a}{b\\;}\\uElseIf{c}{d\\;}\\ElseIf{e}{f\\;}"),
        vec![
            line(0, "if a then"),
            line(1, "b"),
            line(0, "else if c then"),
            line(1, "d"),
            line(0, "else if e then"),
            line(1, "f"),
            line(0, "end if"),
        ]
    );
    assert_eq!(
        texts("\\uIf{a}{b\\;}\\uElse{c\\;}\\uIf{d}{e\\;}\\Else{f\\;}"),
        vec![
            line(0, "if a then"),
            line(1, "b"),
            line(0, "else"),
            line(1, "c"),
            line(0, "if d then"),
            line(1, "e"),
            line(0, "else"),
            line(1, "f"),
            line(0, "end if"),
        ]
    );
}

#[test]
fn a2e_loops_and_blocks() {
    assert_eq!(
        texts("\\For{$i$ \\KwTo $n$}{a\\;}\\ForEach{x}{b\\;}\\ForAll{y}{c\\;}\\While{z}{d\\;}"),
        vec![
            line(0, "for  to  do"),
            line(1, "a"),
            line(0, "end for"),
            line(0, "foreach x do"),
            line(1, "b"),
            line(0, "end foreach"),
            line(0, "forall y do"),
            line(1, "c"),
            line(0, "end forall"),
            line(0, "while z do"),
            line(1, "d"),
            line(0, "end while"),
        ]
    );
    assert_eq!(
        texts("\\Repeat{done}{a\\;}\\Begin{b\\;}"),
        vec![
            line(0, "repeat"),
            line(1, "a"),
            line(0, "until done"),
            line(0, "begin"),
            line(1, "b"),
            line(0, "end")
        ]
    );
    assert_eq!(
        texts("\\Switch{k}{\\Case{1}{a\\;}\\uCase{2}{b\\;}\\Other{c\\;}}"),
        vec![
            line(0, "switch k do"),
            line(1, "case 1 do"),
            line(2, "a"),
            line(1, "end case"),
            line(1, "case 2 do"),
            line(2, "b"),
            line(1, "otherwise do"),
            line(2, "c"),
            line(1, "end"),
            line(0, "end switch"),
        ]
    );
    // One-line forms.
    assert_eq!(
        texts("\\lIf{a}{b\\;}\\lElse{c}\\lForEach{x}{d}\\lWhile{y}{e}"),
        vec![
            line(0, "if a then b"),
            line(0, "else c"),
            line(0, "foreach x do d"),
            line(0, "while y do e")
        ]
    );
}

#[test]
fn a2e_nested_braces() {
    let code = "\\While{a}{\n  \\For{i}{\n    \\eIf{b}{\n      \\If{c}{x\\;}\n    }{\n      y\\;\n    }\n  }\n  z\\;\n}\nw\\;";
    assert_eq!(
        texts(code),
        vec![
            line(0, "while a do"),
            line(1, "for i do"),
            line(2, "if b then"),
            line(3, "if c then"),
            line(4, "x"),
            line(3, "end if"),
            line(2, "else"),
            line(3, "y"),
            line(2, "end if"),
            line(1, "end for"),
            line(1, "z"),
            line(0, "end while"),
            line(0, "w"),
        ]
    );
    // Braces in a statement are text, not a block.
    assert_eq!(
        texts("\\If{a}{set $\\{x\\}$ {here}\\;}")[1],
        line(1, "set  here")
    );
    // Too deep: an error, not a stack overflow.
    let deep = format!(
        "{}x{}",
        "\\If{a}{".repeat(MAX_DEPTH + 1),
        "}".repeat(MAX_DEPTH + 1)
    );
    assert!(render(&deep, 1, true).unwrap_err().contains("deep"));
    let ok = format!("{}x{}", "\\If{a}{".repeat(MAX_DEPTH), "}".repeat(MAX_DEPTH));
    assert!(render(&ok, 1, true).is_ok());
    let huge = "\\While{a}{".repeat(12_000);
    assert!(huge.len() <= MAX_BYTES);
    assert!(render(&huge, 1, true).is_err());
    // Unclosed: to the end of the text.
    assert_eq!(
        texts("\\If{a}{b\\; c"),
        vec![
            line(0, "if a then"),
            line(1, "b"),
            line(1, "c"),
            line(0, "end if")
        ]
    );
}

#[test]
fn a2e_comments() {
    assert_eq!(
        // (A side comment goes on the line before, ended or not.)
        texts("a\\; \\tcp{own line}\nb \\tcp*{at the end}\nc\\;\\tcc{c style}\\tcp*[r]{right}"),
        vec![
            line(0, "a"),
            line(0, "// own line"),
            line(0, "b // at the end"),
            line(0, "c"),
            line(0, "/* c style */ // right"),
        ]
    );
    // A side comment after a block's command goes on its line.
    assert_eq!(
        texts("\\If(\\tcp*[h]{why}){a}{b\\;}")[0],
        line(0, "if a then // why")
    );
}

#[test]
fn a2e_defined_commands() {
    let code = "\\SetKwFunction{FRecurs}{FnRecursive}%\n\\SetKwProg{Fn}{Function}{:}{end}\n\\SetKwProg{Pr}{Procedure}{ is}{}\n\\SetKwInOut{Input}{Input}\\SetKwInOut{Params}{Parameters}\n\\SetKw{Kw}{yield}\\SetKwData{Left}{left}\\SetKwBlock{Block}{start}{stop}\n\\Input{$n$}\\Params{p}\n\\Fn{\\FRecurs{$n$}}{\\Kw \\Left\\;}\n\\Pr{P}{\\Block{x\\;}}";
    assert_eq!(
        texts(code),
        vec![
            line(0, "Input: "),
            line(0, "Parameters: p"),
            line(0, "Function FnRecursive():"),
            line(1, "yield left"),
            line(0, "end"),
            line(0, "Procedure P is"),
            line(1, "start"),
            line(2, "x"),
            line(1, "stop"),
        ]
    );
    let a = render(code, 1, true).unwrap();
    assert!(a.html.contains("<b>Function</b> <tt>FnRecursive</tt>(<img src=\"vn-math:1\" />)<b>:</b>"), "{}", a.html);
    // \FuncSty and the like.
    assert_eq!(
        texts("\\FuncSty{F}(x) \\KwSty{k} \\DataSty{d}\\;"),
        vec![line(0, "F(x) k d")]
    );
}

#[test]
fn a2e_settings() {
    // Read with their arguments and dropped.
    let code = "\\DontPrintSemicolon\\SetAlgoLined\\SetAlgoVlined\\LinesNumbered\\IncMargin{1em}\\SetKwComment{tcp}{//}{}\\SetNlSty{textbf}{}{:}\\SetAlgoNlRelativeSize{-1}\\BlankLine\nx\\;";
    assert_eq!(texts(code), vec![line(0, "x")]);
    // \LinesNotNumbered, \SetAlgoNoEnd, \Indp and \Indm.
    let p = lines("\\LinesNotNumbered a\\;\\LinesNumbered b\\;");
    assert_eq!(
        p.iter().map(|p| p.number).collect::<Vec<_>>(),
        vec![None, Some(1)]
    );
    assert_eq!(
        texts("\\SetAlgoNoEnd\\If{a}{b\\;}"),
        vec![line(0, "if a then"), line(1, "b")]
    );
    // Moved in, but in no block: no vertical line beside it.
    let a = render("\\Indp a\\;\\Indm b\\;", 1, true).unwrap();
    assert!(a.html.contains("-qt-user-state:1; -qt-block-indent:0; text-indent:1px\">"), "{}", a.html);
    assert!(a.html.contains("-qt-user-state:2; -qt-block-indent:0\">"), "{}", a.html);
    // The end lines, and the kind of vertical lines (the title's indent).
    let shown = |settings: &str| {
        let code = format!("{settings}\\If{{a}}{{b\\;}}");
        let a = render(&code, 1, true).unwrap();
        let lines = a.html.chars().nth("<p style=\"-qt-user-state:0; -qt-block-indent:".len());
        (lines.unwrap(), texts(&code).get(2).map(|l| l.1.clone()))
    };
    let end = |text: &str| Some(text.to_string());
    assert_eq!(shown(""), ('0', end("end if")));
    assert_eq!(shown("\\SetAlgoShortEnd"), ('0', end("end")));
    assert_eq!(shown("\\SetAlgoVlined"), ('1', None));
    assert_eq!(shown("\\SetAlgoVlined\\SetAlgoLined"), ('0', end("end if")));
    assert_eq!(shown("\\SetAlgoNoLine\\SetAlgoNoEnd"), ('2', None));
    // The short end is the first word of the block's own.
    let block = "\\SetAlgoShortEnd\\SetKwBlock{B}{start}{stop here}\\B{x\\;}\\If{a}{b\\;}";
    assert_eq!(texts(block)[2].1, "stop");
    assert_eq!(texts(block)[5].1, "end");
    // A foot where an end line would be: not after \uIf, nor for no lines.
    let feet = |code: &str| {
        let html = render(&format!("\\SetAlgoVlined{code}"), 1, true).unwrap().html;
        html.split_once("<!--feet").map(|(_, f)| f.trim_end_matches("-->").trim().to_string())
    };
    assert_eq!(feet("\\While{a}{\\uIf{b}{c\\;}\\Else{d\\;}}").as_deref(), Some("5:1 5:0"));
    assert_eq!(feet("\\While{a}{\\uIf{b}{c\\;}}").as_deref(), Some("3:0"));
    assert_eq!(feet("\\While{a}{}\\uIf{b}{c\\;}"), None);
    assert_eq!(feet("\\SetAlgoNoEnd\\While{a}{b\\;}"), None);
}

#[test]
fn braces_close_only_their_own_blocks() {
    // (Closing the \\IF outside, it was indented one deeper at every repeat.)
    let p = lines(&"\\IF{a}\\If{b}{\\ENDIF}\\ENDIF\n".repeat(200));
    assert_eq!(p.iter().map(|p| p.level).max(), Some(2));
    assert!(render(&"\\IF{a}\\If{b}{\\ENDIF}\n".repeat(200), 1, true).is_err());
}

#[test]
fn conditions_are_italic_and_comments_typewriter() {
    let html = |code: &str| render(code, 1, true).unwrap().html;
    assert!(html("\\While{a}{b\\;}").contains("<b>while</b> <i>a</i> <b>do</b>"));
    assert!(html("\\IF{a}\\ENDIF").contains("<b>if</b> <i>a</i> <b>then</b>"));
    assert!(html("\\lIf{a}{b}").contains("<b>if</b> <i>a</i> <b>then</b> b"));
    assert!(html("\\Repeat{a}{b\\;}").contains("<b>until</b> <i>a</i>"));
    assert!(html("\\tcp{x}").contains("<tt>// x</tt>"));
    // A comment's own line has no number.
    let numbers: Vec<_> = lines("a\\;\\tcp{x}\nb\\;").iter().map(|p| p.number).collect();
    assert_eq!(numbers, vec![Some(1), None, Some(2)]);
    assert!(html("\\tcc{x}").contains("<tt>/* x */</tt>"));
    assert!(html("\\STATE a \\COMMENT{x}").contains("a <tt>// x</tt>"));
}

#[test]
fn a2e_defined_commands_are_bounded() {
    // A long definition is dropped; many uses of a short one end in an error.
    let long = format!("\\SetKw{{A}}{{{}}}\\A\\;", "x".repeat(MAX_MACRO + 1));
    assert_eq!(texts(&long), vec![line(0, "\\A")]);
    let bomb = format!(
        "\\SetKw{{A}}{{{}}}{}",
        "x".repeat(MAX_MACRO - 10),
        "\\A".repeat(60_000)
    );
    assert!(bomb.len() <= MAX_BYTES);
    assert!(render(&bomb, 1, true).unwrap_err().contains("MiB"));
}

#[test]
fn a2e_mixed_with_algpseudocode() {
    // \If without a body in braces is algpseudocode's, in the same block.
    assert_eq!(
        texts("\\If{a}\\State b\\EndIf\n\\If{c}{d\\;}"),
        vec![
            line(0, "if a then"),
            line(1, "b"),
            line(0, "end if"),
            line(0, "if c then"),
            line(1, "d"),
            line(0, "end if")
        ]
    );
    // pseudocode.js's capitals never take a body in braces.
    assert_eq!(
        texts("\\IF{a} {b}\\ENDIF"),
        vec![line(0, "if a then b"), line(0, "end if")]
    );
}

/// The two examples of algorithm2e's manual (section "Two more complete
/// examples" style), as they are written in papers.
#[test]
fn a2e_paper_examples() {
    let code = r"\begin{algorithm}[H]
\DontPrintSemicolon
\SetAlgoLined
\KwResult{Write here the result}
\SetKwInOut{Input}{Input}\SetKwInOut{Output}{Output}
\Input{Write here the input}
\Output{Write here the output}
\BlankLine
\While{While condition}{
    instructions\;
    \eIf{condition}{
        instructions1\;
        instructions2\;
    }{
        instructions3\;
    }
}
\caption{While loop with If/Else condition}
\end{algorithm}";
    let a = render(code, 4, true).unwrap();
    assert!(
        a.html
            .contains("<b>Algorithm 4:</b> While loop with If/Else condition")
    );
    let p = lines(code);
    let shown: Vec<_> = p
        .iter()
        .map(|p| (p.number, p.level, p.text.as_str()))
        .collect();
    assert_eq!(
        shown,
        vec![
            (None, 0, "Result: Write here the result"),
            (None, 0, "Input: Write here the input"),
            (None, 0, "Output: Write here the output"),
            (Some(1), 0, "while While condition do"),
            (Some(2), 1, "instructions"),
            (Some(3), 1, "if condition then"),
            (Some(4), 2, "instructions1"),
            (Some(5), 2, "instructions2"),
            (Some(6), 1, "else"),
            (Some(7), 2, "instructions3"),
            (Some(8), 1, "end if"),
            (Some(9), 0, "end while"),
        ]
    );
    let code = r"\begin{algorithm}
\caption{Recursive function}\label{alg:rec}
\SetKwFunction{FRecurs}{FnRecursive}%
\SetKwProg{Fn}{Function}{:}{}
\Fn{\FRecurs{$n$}}{
    \uIf{$n = 0$}{
        \KwRet{$1$}\;
    }
    \Else{
        \KwRet{$n \cdot$ \FRecurs{$n - 1$}}\;  \tcp*{recursion}
    }
}
\end{algorithm}";
    assert_eq!(
        texts(code),
        vec![
            line(0, "Function FnRecursive():"),
            line(1, "if  then"),
            line(2, "return "),
            line(1, "else"),
            line(2, "return  FnRecursive() // recursion"),
            line(1, "end if"),
        ]
    );
    assert_eq!(render(code, 1, true).unwrap().math.len(), 5);
}

#[test]
fn unclosed_math_is_searched_once() {
    // Each unclosed opener searched to the end again: a 128 KiB line of them
    // took 5.3 s in a release build. Now each byte is looked at about once.
    // (Dollars close each other, so at most one is left open in a text.)
    for start in ["\\STATE ", "\\STATE $ ", "\\STATE $$ "] {
        let mut code = start.to_string();
        while code.len() + 3 <= MAX_BYTES {
            code.push_str("\\( ");
        }
        let mut parser = Parser::new(&code, true, Style::default());
        parser.run().unwrap();
        assert!(parser.math.is_empty(), "{start}");
        assert!(
            parser.math_scanned <= 2 * code.len(),
            "{start}: {} bytes searched for {}",
            parser.math_scanned,
            code.len()
        );
    }
    // Closed math after unclosed openers is still found.
    let a = render("\\STATE \\( a \\( b \\) $ c $ d", 1, true).unwrap();
    assert_eq!(a.math, vec!["a \\( b".to_string(), "c".to_string()]);
    // A `\\` before a close still hides it, also after an unclosed opener.
    let b = render("\\STATE $ \\( x \\\\) y \\)", 1, true).unwrap();
    assert_eq!(b.math, vec!["x \\\\) y".to_string()]);
}

#[test]
fn unnumbered_lines_keep_their_nesting() {
    let p = lines("\\LinesNotNumbered\n\\KwIn{n}\n\\If{a}{b\\;}\n\\LinesNumbered c\\;");
    let shown: Vec<_> = p.iter().map(|p| (p.number, p.statement, p.level, p.text.as_str())).collect();
    assert_eq!(
        shown,
        vec![
            (None, false, 0, "Input: n"),
            (None, true, 0, "if a then"),
            (None, true, 1, "b"),
            (None, true, 0, "end if"),
            (Some(1), true, 0, "c"),
        ]
    );
}
