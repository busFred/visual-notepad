//! Document formatter: parse with GFM extensions and print back as CommonMark.

use comrak::nodes::NodeHtmlBlock;
use comrak::options::ListStyleType;
use comrak::{Arena, Options, format_commonmark, parse_document};

fn options() -> Options<'static> {
    let mut options = Options::default();
    options.extension.table = true;
    options.extension.strikethrough = true;
    options.extension.autolink = true;
    options.extension.tasklist = true;
    options.extension.footnotes = true;
    options.extension.math_dollars = true;
    options.extension.latex_algorithms = true;
    options.extension.front_matter_delimiter = Some("---".to_string());
    options.render.width = 0;
    // Indented code becomes fenced so every code block looks the same.
    options.render.prefer_fenced = true;
    options.render.list_style = ListStyleType::Dash;
    options
}

pub fn format(markdown: &str) -> String {
    let options = options();
    let arena = Arena::new();
    let root = parse_document(&arena, markdown, &options);
    let mut out = String::new();
    if format_commonmark(root, &options, &mut out).is_err() {
        return markdown.to_string();
    }
    align_tables(&out)
}

/// Terminal columns taken by a string; wide East Asian characters take two.
fn display_width(text: &str) -> usize {
    text.chars()
        .map(|c| match c as u32 {
            0x0300..=0x036F | 0x200B..=0x200D | 0xFE00..=0xFE0F => 0,
            0x1100..=0x115F
            | 0x2E80..=0xA4CF
            | 0xAC00..=0xD7A3
            | 0xF900..=0xFAFF
            | 0xFE30..=0xFE6F
            | 0xFF00..=0xFF60
            | 0xFFE0..=0xFFE6
            | 0x1F300..=0x1F64F
            | 0x1F900..=0x1F9FF
            | 0x20000..=0x3FFFD => 2,
            _ => 1,
        })
        .sum()
}

/// Splits `prefix| a | b |` into the prefix and trimmed cells. The prefix is
/// whatever list or quote markers precede the first pipe.
pub(crate) fn split_row(line: &str) -> Option<(&str, Vec<String>)> {
    let (prefix, body) = row_parts(line)?;
    let mut cells = vec![String::new()];
    let mut escaped = false;
    for c in body.chars() {
        if escaped {
            escaped = false;
        } else if c == '\\' {
            escaped = true;
        } else if c == '|' {
            cells.push(String::new());
            continue;
        }
        cells.last_mut().unwrap().push(c);
    }
    Some((prefix, cells.iter().map(|c| c.trim().to_string()).collect()))
}

/// The prefix and the text between the first and the closing pipe, if the
/// line is a table row. Cheap: no allocation.
pub(crate) fn row_parts(line: &str) -> Option<(&str, &str)> {
    let bar = line.find('|')?;
    let prefix = &line[..bar];
    if !prefix
        .chars()
        .all(|c| matches!(c, ' ' | '>' | '-' | '*' | '+' | '.' | ')') || c.is_ascii_digit())
    {
        return None;
    }
    let body = line[bar + 1..].trim_end();
    let body = body.strip_suffix('|').filter(|b| !b.ends_with('\\'))?;
    Some((prefix, body))
}

/// Column alignment from a delimiter cell like `:---:`; None if it isn't one.
pub(crate) fn delimiter_alignment(cell: &str) -> Option<(bool, bool)> {
    let inner = cell.trim_start_matches(':').trim_end_matches(':');
    let valid = !inner.is_empty() && inner.chars().all(|c| c == '-');
    (valid && cell.len() - inner.len() <= 2).then(|| (cell.starts_with(':'), cell.ends_with(':')))
}

/// comrak escapes the marks of a note box's first line (`> \[\!NOTE\]`),
/// which means the same but is not how anyone writes it: the line without
/// them, or `None` for any other.
fn note_line(line: &str) -> Option<String> {
    let text = line.trim_start_matches([' ', '>']);
    let prefix = &line[..line.len() - text.len()];
    let (name, after) = text.strip_prefix("\\[")?.trim_start_matches('\\').strip_prefix('!')?.split_once("\\]")?;
    let known = ["note", "tip", "important", "warning", "caution"];
    (prefix.contains('>') && matches!(after, "" | "\\") && known.iter().any(|k| name.eq_ignore_ascii_case(k)))
        .then(|| format!("{prefix}[!{name}]{after}"))
}

/// comrak prints tables with minimal padding; pad every column to its widest
/// cell. Works on the printed text, skipping fenced code and LaTeX algorithms.
fn align_tables(text: &str) -> String {
    let lines: Vec<&str> = text.split('\n').collect();
    let mut out = String::with_capacity(text.len() + text.len() / 16);
    let mut fence: Option<(char, usize)> = None;
    let mut i = 0;
    while i < lines.len() {
        let line = lines[i];
        let trimmed = line.trim_start_matches([' ', '>']);
        if fence.is_none()
            && let Some(end) = latex_end(&lines, i)
        {
            for line in &lines[i..end] {
                push_line(&mut out, i > 0, line);
                i += 1;
            }
            continue;
        }
        if let Some((ch, len)) = fence {
            let run = trimmed.chars().take_while(|&c| c == ch).count();
            if run >= len && trimmed[run..].trim().is_empty() {
                fence = None;
            }
        } else if let Some(ch) = trimmed.chars().next().filter(|&c| c == '`' || c == '~') {
            let run = trimmed.chars().take_while(|&c| c == ch).count();
            if run >= 3 {
                fence = Some((ch, run));
            }
        }
        if fence.is_none()
            && let Some(end) = table_end(&lines, i)
        {
            for row in align_table(&lines[i..end]) {
                let not_first = i > 0 || !out.is_empty();
                push_line(&mut out, not_first, &row);
            }
            i = end;
            continue;
        }
        let note = if fence.is_none() { note_line(line) } else { None };
        push_line(&mut out, i > 0, note.as_deref().unwrap_or(line));
        i += 1;
    }
    out
}

/// End (exclusive) of the LaTeX algorithm starting at `start`, if one does,
/// as the parser reads them (see `latex_algorithms` in comrak). One never
/// closed runs to the end, unless it is indented as code is.
pub(crate) fn latex_end(lines: &[&str], start: usize) -> Option<usize> {
    let line = lines[start].trim_start_matches([' ', '>']);
    let latex = NodeHtmlBlock::latex_start(line)?;
    let ends = |l: &&str| NodeHtmlBlock::latex_end(latex, l);
    match lines[start..].iter().position(ends) {
        Some(n) => Some(start + n + 1),
        None if lines[start][..lines[start].len() - line.len()].ends_with("    ") => None,
        None => Some(lines.len()),
    }
}

/// Appends a line, preceded by a newline unless it is the first.
fn push_line(out: &mut String, not_first: bool, line: &str) {
    if not_first {
        out.push('\n');
    }
    out.push_str(line);
}

/// End (exclusive) of the table starting at `start`, if one does.
pub(crate) fn table_end(lines: &[&str], start: usize) -> Option<usize> {
    // Most lines are not rows; reject them without splitting.
    row_parts(lines[start])?;
    row_parts(lines.get(start + 1)?)?;
    let (_, header) = split_row(lines[start])?;
    let (prefix, delimiter) = split_row(lines.get(start + 1)?)?;
    if !prefix.chars().all(|c| matches!(c, ' ' | '>'))
        || delimiter.len() != header.len()
        || !delimiter.iter().all(|c| delimiter_alignment(c).is_some())
    {
        return None;
    }
    let mut end = start + 2;
    while end < lines.len()
        && row_parts(lines[end]).is_some_and(|(p, _)| p.chars().all(|c| matches!(c, ' ' | '>')))
    {
        end += 1;
    }
    Some(end)
}

pub(crate) fn align_table(lines: &[&str]) -> Vec<String> {
    let rows: Vec<(&str, Vec<String>)> = lines.iter().filter_map(|l| split_row(l)).collect();
    let alignment: Vec<(bool, bool)> = rows[1]
        .1
        .iter()
        .map(|c| delimiter_alignment(c).unwrap_or((false, false)))
        .collect();
    let body = std::iter::once(&rows[0])
        .chain(&rows[2..])
        .map(|(prefix, cells)| (*prefix, cells.as_slice()));
    aligned_rows(body, rows.len() - 1, rows[1].0, &alignment[..rows[0].1.len()])
}

/// The aligned lines of a table: the first of `rows` (the header), a
/// delimiter line after `delimiter_prefix` with `alignment` (which also
/// gives the number of columns), then the other rows; `count` of them in
/// all. Every column is as wide as its widest cell (at least 3). Missing
/// cells are empty, extra ones are dropped.
pub(crate) fn aligned_rows<'a, I>(rows: I, count: usize, delimiter_prefix: &str, alignment: &[(bool, bool)]) -> Vec<String>
where
    I: Iterator<Item = (&'a str, &'a [String])> + Clone,
{
    let columns = alignment.len();
    let mut widths = vec![3usize; columns];
    for (_, cells) in rows.clone() {
        for (w, cell) in widths.iter_mut().zip(cells) {
            *w = (*w).max(display_width(cell));
        }
    }
    let row_width = widths.iter().sum::<usize>() + 3 * columns + 1;
    let mut out = Vec::with_capacity(count + 1);
    for (n, (prefix, cells)) in rows.enumerate() {
        let mut line = String::with_capacity(prefix.len() + row_width + 8);
        line.push_str(prefix);
        line.push('|');
        for (col, &(left, right)) in alignment.iter().enumerate() {
            let cell = cells.get(col).map_or("", String::as_str);
            let gap = widths[col].saturating_sub(display_width(cell));
            let (before, after) = match (left, right) {
                (true, true) => (gap / 2, gap - gap / 2),
                (false, true) => (gap, 0),
                _ => (0, gap),
            };
            line.push(' ');
            push_spaces(&mut line, before);
            line.push_str(cell);
            push_spaces(&mut line, after);
            line.push_str(" |");
        }
        out.push(line);
        if n == 0 {
            let mut line = String::with_capacity(delimiter_prefix.len() + row_width);
            line.push_str(delimiter_prefix);
            line.push('|');
            for (col, &(left, right)) in alignment.iter().enumerate() {
                line.push(' ');
                if left {
                    line.push(':');
                }
                for _ in 0..widths[col] - usize::from(left) - usize::from(right) {
                    line.push('-');
                }
                if right {
                    line.push(':');
                }
                line.push_str(" |");
            }
            out.push(line);
        }
    }
    out
}

fn push_spaces(line: &mut String, n: usize) {
    for _ in 0..n {
        line.push(' ');
    }
}

#[cfg(test)]
mod tests {
    use super::format;

    #[test]
    fn note_boxes_keep_their_first_line() {
        let doc = "> [!NOTE]\n> text\n\n> [!warning]\n>\n> - a\n\n```\n> \\[!NOTE\\]\n```\n\n> [!NOTE] a \\* b\n";
        let once = format(doc);
        assert!(once.starts_with("> [!NOTE]\n> text\n\n> [!warning]\n> \n> - a\n"), "{once}");
        assert!(once.contains("```\n> \\[!NOTE\\]\n```") && once.contains("a \\* b"), "{once}");
        assert_eq!(format(&once), once);
    }

    #[test]
    fn already_formatted_text_is_unchanged() {
        let doc = "---\ntitle: x\n---\n\n# Title\n\nSome *emphasis* and **strong** text.\n\n- one\n- two\n  - nested\n\n1. first\n2. second\n\n> quote\n\n```rust\nfn main() {}\n```\n";
        let once = format(doc);
        assert_eq!(format(&once), once);
    }

    #[test]
    fn formatting_is_idempotent() {
        let doc = "Title\n=====\n\n* a\n* b\n\n    indented code\n\n| a | b |\n|--|--|\n| long cell | x |\n\n- [ ] todo\n- [x] done\n\n$$\nx^2\n$$\n\nText $a_b$ here.\n";
        let once = format(doc);
        assert_eq!(format(&once), once);
    }

    #[test]
    fn front_matter_is_preserved() {
        let doc = "---\ntitle:   Spaced\ntags: [a,  b]\n---\n\n# Heading\n";
        let out = format(doc);
        assert!(
            out.starts_with("---\ntitle:   Spaced\ntags: [a,  b]\n---\n"),
            "{out}"
        );
        assert!(out.contains("# Heading"));
    }

    #[test]
    fn latex_algorithms_are_preserved() {
        let algorithm = "\\begin{algorithm}[H]\n\\If{$a_b * c_d$}{\n    x\\;\n\n    \\tcp{*y*}\n}\n\\end{algorithm}\n";
        let table = "\\begin{algorithm}\n|a|\n|-|\n|x|lost|\n```\n% \\end{algorithm}\n|b|\n|-|\n\\end{algorithm}\n";
        let doc = format!("{table}\n|a|b|\n|-|-|\n|cc|d|\n");
        let out = format(&doc);
        assert!(out.starts_with(table) && out.ends_with("| a   | b   |\n| --- | --- |\n| cc  | d   |\n"), "{out}");
        let doc = format!("Text\n{algorithm}\nMore\n");
        let out = format(&doc);
        assert!(out.contains(algorithm), "{out}");
        assert_eq!(format(&out), out);
    }

    #[test]
    fn math_is_preserved() {
        let doc = "Inline $a_b + c_d$ math.\n\n$$\n\\frac{a_1}{b_2}\n$$\n";
        let out = format(doc);
        assert!(out.contains("$a_b + c_d$"), "{out}");
        assert!(out.contains("$$\n\\frac{a_1}{b_2}\n$$"), "{out}");
    }

    #[test]
    fn tables_are_realigned() {
        let out = format("| a | b |\n|--|--|\n| long cell | x |\n");
        assert_eq!(
            out,
            "| a         | b   |\n| --------- | --- |\n| long cell | x   |\n"
        );
    }

    #[test]
    fn table_alignment_and_code_fences() {
        let out =
            format("| a | b |\n|:-|-:|\n| x | 12345 |\n\n```\n| not | table |\n|--|--|\n```\n");
        assert!(
            out.starts_with("| a   |     b |\n| :-- | ----: |\n| x   | 12345 |\n"),
            "{out}"
        );
        assert!(out.contains("| not | table |\n|--|--|\n"), "{out}");
    }

    #[test]
    fn task_boxes_are_preserved() {
        let out = format("* [ ] todo\n* [x] done\n");
        assert_eq!(out, "- [ ] todo\n- [x] done\n");
    }

    #[test]
    fn bullets_headings_and_fences_are_normalised() {
        let out = format("Title\n=====\n\n* a\n* b\n\nPara\n\n    code\n\n~~~\ntilde\n~~~\n");
        assert!(out.starts_with("# Title\n"), "{out}");
        assert!(out.contains("- a\n- b\n"), "{out}");
        assert!(out.contains("```\ncode\n```"), "{out}");
        assert!(!out.contains("~~~"), "{out}");
    }

    #[test]
    fn long_lines_are_not_wrapped() {
        let line = "word ".repeat(80);
        let out = format(&format!("{}\n", line.trim_end()));
        assert_eq!(out.trim_end().lines().count(), 1);
    }
}
