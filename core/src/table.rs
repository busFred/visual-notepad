//! Editing of GFM pipe tables as text: find the table around a line, and
//! rewrite it (rows, columns, alignment, sorting, one cell) as aligned text.
//!
//! Rows are numbered from the header (row 0) down; the delimiter line is not
//! a row. Columns are numbered from 0. Lines are 0-based and columns are
//! UTF-16 offsets within a line, the units of the Qt document.

use crate::ffi::{TableCell, TableEdit, TableInfo, TableOp};
use crate::format::{aligned_rows, delimiter_alignment, latex_end, split_row, table_end};

/// Lines `[first, end)` of the table that holds `line`, if one does. Skips
/// fenced code and LaTeX algorithms, like the formatter.
#[cfg(test)]
pub fn find(text: &str, line: usize) -> Option<(usize, usize)> {
    let lines: Vec<&str> = text.split('\n').collect();
    find_in(&lines, line)
}

fn find_in(lines: &[&str], line: usize) -> Option<(usize, usize)> {
    let mut fence: Option<(char, usize)> = None;
    let mut i = 0;
    while i < lines.len() && i <= line {
        let trimmed = lines[i].trim_start_matches([' ', '>']);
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
            && let Some(end) = latex_end(lines, i)
        {
            i = end;
            continue;
        }
        if fence.is_none()
            && let Some(end) = table_end(lines, i)
        {
            if line < end {
                return Some((i, end));
            }
            i = end;
            continue;
        }
        i += 1;
    }
    None
}

/// A table as cells. `cells[0]` is the header; every row has `cols` cells.
struct Table {
    /// Text before the first pipe of the header line (list or quote markers).
    header_prefix: String,
    /// Text before the first pipe of the delimiter line; new rows get it.
    new_prefix: String,
    /// Per row, as written; `header_prefix` for the header.
    prefixes: Vec<String>,
    cells: Vec<Vec<String>>,
    /// (left colon, right colon) per column.
    align: Vec<(bool, bool)>,
}

fn within_budget(rows: usize, cols: usize) -> bool {
    cols <= 1000 && rows.saturating_mul(cols) <= 1_000_000
}

impl Table {
    fn parse(lines: &[&str]) -> Option<Table> {
        let (header_prefix, header) = split_row(lines.first()?)?;
        let (new_prefix, delimiter) = split_row(lines.get(1)?)?;
        let cols = header.len();
        if !within_budget(lines.len() - 1, cols) {
            return None;
        }
        let align = delimiter
            .iter()
            .map(|c| delimiter_alignment(c).unwrap_or((false, false)))
            .collect::<Vec<_>>();
        if cols == 0 || align.len() != cols {
            return None;
        }
        let mut prefixes = vec![header_prefix.to_string()];
        let mut cells = vec![header];
        for line in &lines[2..] {
            let (prefix, mut row) = split_row(line)?;
            row.resize(cols, String::new());
            prefixes.push(prefix.to_string());
            cells.push(row);
        }
        Some(Table {
            header_prefix: header_prefix.to_string(),
            new_prefix: new_prefix.to_string(),
            prefixes,
            cells,
            align,
        })
    }

    fn rows(&self) -> usize {
        self.cells.len()
    }

    fn cols(&self) -> usize {
        self.align.len()
    }

    fn blank_row(&self) -> Vec<String> {
        vec![String::new(); self.cols()]
    }

    /// The aligned lines of the table, header, delimiter, then body rows.
    fn lines(&self) -> Vec<String> {
        let rows = self.prefixes.iter().zip(&self.cells).map(|(p, c)| (p.as_str(), c.as_slice()));
        aligned_rows(rows, self.rows(), &self.new_prefix, &self.align)
    }

    fn insert_row(&mut self, at: usize) {
        let blank = self.blank_row();
        self.cells.insert(at, blank);
        self.prefixes.insert(at, self.new_prefix.clone());
    }

    fn swap_rows(&mut self, a: usize, b: usize) {
        self.cells.swap(a, b);
        self.prefixes.swap(a, b);
    }
}

/// Char indices of the pipes that are not escaped.
fn pipes(line: &str) -> Vec<usize> {
    let mut found = Vec::new();
    let mut escaped = false;
    for (i, c) in line.chars().enumerate() {
        if escaped {
            escaped = false;
        } else if c == '\\' {
            escaped = true;
        } else if c == '|' {
            found.push(i);
        }
    }
    found
}

fn utf16_to_char(line: &str, offset: usize) -> usize {
    let mut units = 0;
    for (i, c) in line.chars().enumerate() {
        if units >= offset {
            return i;
        }
        units += c.len_utf16();
    }
    line.chars().count()
}

fn char_to_utf16(line: &str, index: usize) -> usize {
    line.chars().take(index).map(char::len_utf16).sum()
}

/// The column of the cell holding char `index` of a row of `cols` columns.
fn column_at(line: &str, index: usize, cols: usize) -> usize {
    let before = pipes(line).iter().filter(|&&p| p < index).count();
    before.saturating_sub(1).min(cols.saturating_sub(1))
}

/// Char range of the text of cell `col` in `line` (trimmed). An empty cell
/// gives an empty range where its text would go.
fn cell_range(line: &str, col: usize) -> Option<(usize, usize)> {
    let p = pipes(line);
    let (open, close) = (*p.get(col)?, *p.get(col + 1)?);
    let chars: Vec<char> = line.chars().collect();
    let mut start = open + 1;
    let mut end = close;
    while start < end && chars[start].is_whitespace() {
        start += 1;
    }
    while end > start && chars[end - 1].is_whitespace() {
        end -= 1;
    }
    if start == end {
        // Empty: after the space that follows the pipe, if there is one.
        start = if open + 1 < close && chars[open + 1] == ' ' { open + 2 } else { open + 1 };
        end = start;
    }
    Some((start, end))
}

fn align_code(align: (bool, bool)) -> u8 {
    match align {
        (false, false) => 0,
        (true, false) => 1,
        (true, true) => 2,
        (false, true) => 3,
    }
}

/// The line of `table` that holds `row`.
fn line_of_row(row: usize) -> usize {
    if row == 0 { 0 } else { row + 1 }
}

pub(super) fn unfound_info() -> TableInfo {
    TableInfo {
        found: false,
        first_line: 0,
        last_line: 0,
        rows: 0,
        cols: 0,
        row: 0,
        col: 0,
        alignment: 0,
        aligned: true,
        html: false,
        available: 0,
    }
}

/// Operations use the bridge discriminants as bit positions.
pub(super) fn bit(op: TableOp) -> u32 { 1 << op.repr }

fn pipe_available(rows: usize, cols: usize, row: usize, col: usize, aligned: bool, html: bool) -> u32 {
    let mut bits = 0;
    for repr in 0..=TableOp::ToPipe.repr {
        let op = TableOp { repr };
        let accepted = match op {
            TableOp::RowAbove | TableOp::DeleteRow => row > 0,
            TableOp::DeleteColumn => cols > 1,
            TableOp::RowUp => row > 1,
            TableOp::RowDown => row > 0 && row + 1 < rows,
            TableOp::ColumnBefore => col > 0,
            TableOp::ColumnAfter => col + 1 < cols,
            TableOp::SortAscending | TableOp::SortDescending => rows > 2,
            TableOp::Realign => !aligned,
            TableOp::ToHtml => html,
            TableOp::ToPipe => false,
            _ => true,
        };
        if accepted { bits |= bit(op); }
    }
    bits
}

/// Tables with more lines than this are not checked for `aligned` (which
/// takes realigning the whole table): they say they are not.
const ALIGNED_CHECK_MAX: usize = 500;

pub fn info(text: &str, line: usize, column: usize) -> TableInfo {
    let lines: Vec<&str> = text.split('\n').collect();
    let Some((first, end)) = find_in(&lines, line) else {
        return crate::html_table::info(text, line, column);
    };
    // Asked after every keystroke in a table: only the header and the
    // delimiter line are read (table_end checked the delimiter's cells).
    let (Some((_, header)), Some((_, delimiter))) = (split_row(lines[first]), split_row(lines[first + 1])) else {
        return unfound_info();
    };
    let cols = header.len();
    if cols == 0 || delimiter.len() != cols || !within_budget(end - first - 1, cols) {
        return unfound_info();
    }
    let at = line - first;
    // The delimiter line counts as the header.
    let row = at.saturating_sub(1);
    let index = utf16_to_char(lines[line], column);
    let col = column_at(lines[line], index, cols);
    let alignment = delimiter_alignment(&delimiter[col]).unwrap_or((false, false));
    let aligned = end - first <= ALIGNED_CHECK_MAX
        && (end - first - 1).saturating_mul(cols) <= 50_000
        && Table::parse(&lines[first..end]).is_some_and(|table| table.lines() == lines[first..end]);
    TableInfo {
        found: true,
        first_line: first,
        last_line: end - 1,
        rows: end - first - 1,
        cols,
        row,
        col,
        alignment: align_code(alignment),
        aligned,
        html: false,
        available: pipe_available(end - first - 1, cols, row, col, aligned,
            lines[first..end].iter().all(|l| split_row(l).is_some_and(|(p, _)| p.trim().is_empty()))),
    }
}

pub fn cell(text: &str, line: usize, row: usize, col: usize) -> TableCell {
    let none = TableCell { found: false, line: 0, start: 0, end_line: 0, end: 0, text: String::new() };
    let lines: Vec<&str> = text.split('\n').collect();
    let Some((first, end)) = find_in(&lines, line) else {
        return crate::html_table::cell(text, line, row, col);
    };
    let target = first + line_of_row(row);
    if target >= end {
        return none;
    }
    let source = lines[target];
    let Some((start, stop)) = cell_range(source, col) else {
        return none;
    };
    TableCell {
        found: true,
        line: target,
        end_line: target,
        start: char_to_utf16(source, start),
        end: char_to_utf16(source, stop),
        text: source.chars().skip(start).take(stop - start).collect(),
    }
}

/// A cell's text as it goes into a row: one line, pipes escaped.
fn clean_cell(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut escaped = false;
    let flat = text.replace("\r\n", "\n").replace(['\r', '\n'], "<br>");
    for c in flat.trim().chars() {
        if escaped {
            escaped = false;
        } else if c == '\\' {
            escaped = true;
        } else if c == '|' {
            out.push('\\');
        }
        out.push(c);
    }
    out
}

pub(super) fn number(cell: &str) -> Option<f64> {
    cell.trim().replace(',', "").parse().ok()
}

fn sort_body(table: &mut Table, col: usize, descending: bool) {
    let mut body: Vec<(String, Vec<String>)> = table
        .prefixes
        .drain(1..)
        .zip(table.cells.drain(1..))
        .collect();
    body.sort_by(|a, b| {
        let (x, y) = (&a.1[col], &b.1[col]);
        let order = match (number(x), number(y)) {
            (Some(p), Some(q)) => p.partial_cmp(&q).unwrap_or(std::cmp::Ordering::Equal),
            _ => x.to_lowercase().cmp(&y.to_lowercase()),
        };
        if descending { order.reverse() } else { order }
    });
    for (prefix, row) in body {
        table.prefixes.push(prefix);
        table.cells.push(row);
    }
}

pub(super) fn refused() -> TableEdit {
    TableEdit {
        ok: false,
        changed: false,
        remove: false,
        first_line: 0,
        last_line: 0,
        replacement: String::new(),
        caret_line: 0,
        caret_column: 0,
        keep_before: 0,
        keep_after: 0,
    }
}

/// Applies `op` to the table holding `line`. `row` and `col` name the cell
/// the operation is about; `arg` is the new text for `SetCell`.
pub fn edit(text: &str, line: usize, op: TableOp, row: usize, col: usize, arg: &str) -> TableEdit {
    edit_rect(text, line, op, row, col, 1, 1, arg)
}

/// `edit`, with `SetCell` setting the text of all the cells of the
/// `span_rows` x `span_cols` rectangle that starts at (`row`, `col`).
#[allow(clippy::too_many_arguments)]
pub(super) fn edit_rect(
    text: &str,
    line: usize,
    op: TableOp,
    row: usize,
    col: usize,
    span_rows: usize,
    span_cols: usize,
    arg: &str,
) -> TableEdit {
    let lines: Vec<&str> = text.split('\n').collect();
    let Some((first, end)) = find_in(&lines, line) else {
        return crate::html_table::edit_rect(text, line, op, row, col, span_rows, span_cols, arg);
    };
    let Some(mut table) = Table::parse(&lines[first..end]) else {
        return refused();
    };
    let (rows, cols) = (table.rows(), table.cols());
    if row >= rows || col >= cols {
        return refused();
    }
    let grow_row = matches!(op, TableOp::RowAbove | TableOp::RowBelow);
    let grow_col = matches!(op, TableOp::ColumnLeft | TableOp::ColumnRight);
    if !within_budget(
        if grow_row { rows.saturating_add(span_rows) } else { rows },
        if grow_col { cols.saturating_add(span_cols) } else { cols },
    ) {
        return refused();
    }
    let (mut at_row, mut at_col) = (row, col);
    match op {
        TableOp::RowAbove => {
            if row == 0 {
                return refused();
            }
            for _ in 0..span_rows {
                table.insert_row(row);
            }
        }
        TableOp::RowBelow => {
            for _ in 0..span_rows {
                table.insert_row(row + 1);
            }
            at_row = row + 1;
        }
        TableOp::ColumnLeft | TableOp::ColumnRight => {
            let at = col + usize::from(op == TableOp::ColumnRight);
            for r in &mut table.cells {
                r.splice(at..at, std::iter::repeat_n(String::new(), span_cols));
            }
            table.align.splice(at..at, std::iter::repeat_n((false, false), span_cols));
            at_col = at;
        }
        TableOp::DeleteRow => {
            if row == 0 {
                return refused();
            }
            let end = (row + span_rows).min(rows);
            table.cells.drain(row..end);
            table.prefixes.drain(row..end);
            at_row = row.min(table.rows() - 1);
        }
        TableOp::DeleteColumn => {
            let end = (col + span_cols).min(cols);
            if end - col >= cols {
                return refused();
            }
            for r in &mut table.cells {
                r.drain(col..end);
            }
            table.align.drain(col..end);
            at_col = col.min(table.cols() - 1);
        }
        TableOp::DeleteTable => {
            return TableEdit {
                ok: true,
                changed: true,
                remove: true,
                first_line: first,
                last_line: end - 1,
                replacement: String::new(),
                caret_line: first,
                caret_column: 0,
                keep_before: 0,
                keep_after: 0,
            };
        }
        TableOp::RowUp => {
            if row < 2 {
                return refused();
            }
            table.swap_rows(row, row - 1);
            at_row = row - 1;
        }
        TableOp::RowDown => {
            if row == 0 || row + 1 >= rows {
                return refused();
            }
            table.swap_rows(row, row + 1);
            at_row = row + 1;
        }
        TableOp::ColumnBefore => {
            if col == 0 {
                return refused();
            }
            for r in &mut table.cells {
                r.swap(col, col - 1);
            }
            table.align.swap(col, col - 1);
            at_col = col - 1;
        }
        TableOp::ColumnAfter => {
            if col + 1 >= cols {
                return refused();
            }
            for r in &mut table.cells {
                r.swap(col, col + 1);
            }
            table.align.swap(col, col + 1);
            at_col = col + 1;
        }
        TableOp::AlignNone | TableOp::AlignLeft | TableOp::AlignCenter | TableOp::AlignRight => {
            let value = match op {
                TableOp::AlignLeft => (true, false),
                TableOp::AlignCenter => (true, true),
                TableOp::AlignRight => (false, true),
                _ => (false, false),
            };
            for a in &mut table.align[col..(col + span_cols).min(cols)] {
                *a = value;
            }
        }
        TableOp::SortAscending | TableOp::SortDescending => {
            if rows < 3 {
                return refused();
            }
            sort_body(&mut table, col, op == TableOp::SortDescending);
        }
        TableOp::Transpose => {
            let swapped: Vec<Vec<String>> = (0..cols)
                .map(|c| table.cells.iter().map(|r| r[c].clone()).collect())
                .collect();
            let new_cols = rows;
            table.prefixes = vec![table.header_prefix.clone()];
            table.prefixes.extend(vec![table.new_prefix.clone(); cols - 1]);
            table.cells = swapped;
            table.align = vec![(false, false); new_cols];
            at_row = 0;
            at_col = 0;
        }
        TableOp::ToHtml => {
            if !table.prefixes.iter().chain([&table.new_prefix]).all(|p| p.trim().is_empty()) {
                return refused();
            }
            let mut options = crate::md::options(false, false);
            let rewrite = std::sync::Arc::new(|url: &str| crate::render::document_url(url).to_owned());
            options.extension.link_url_rewriter = Some(rewrite.clone());
            options.extension.image_url_rewriter = Some(rewrite);
            let mut out = vec!["<table>".to_string(), "  <thead>".to_string()];
            for (r, cells) in table.cells.iter().enumerate() {
                if r == 1 {
                    out.push("  </thead>".into());
                    out.push("  <tbody>".into());
                }
                out.push("    <tr>".into());
                for (c, value) in cells.iter().enumerate() {
                    let tag = if r == 0 { "th" } else { "td" };
                    let align = match align_code(table.align[c]) {
                        1 => " align=\"left\"", 2 => " align=\"center\"", 3 => " align=\"right\"", _ => "",
                    };
                    let rendered = comrak::markdown_to_html(&value.replace("\\|", "|"), &options);
                    let rendered = rendered.trim_end_matches('\n');
                    let rendered = rendered.strip_prefix("<p>").and_then(|s| s.strip_suffix("</p>")).unwrap_or(rendered);
                    out.push(format!("      <{tag}{align}>{rendered}</{tag}>"));
                }
                out.push("    </tr>".into());
            }
            out.push(if rows > 1 { "  </tbody>" } else { "  </thead>" }.into());
            out.push("</table>".into());
            let replacement = out.join("\n");
            let target = crate::html_table::cell(&replacement, 0, 0, 0);
            let (keep_before, keep_after) = unchanged_ends(&lines[first..end], &out);
            return TableEdit { ok: true, changed: true, remove: false, first_line: first, last_line: end - 1,
                replacement, caret_line: first + target.line, caret_column: target.start, keep_before, keep_after };
        }
        TableOp::Realign => {}
        TableOp::SetCell => {
            let value = clean_cell(arg);
            for r in row..(row + span_rows).min(rows) {
                for c in col..(col + span_cols).min(cols) {
                    table.cells[r][c] = value.clone();
                }
            }
        }
        _ => return refused(),
    }
    let output = table.lines();
    let original = &lines[first..end];
    let (keep_before, keep_after) = unchanged_ends(original, &output);
    // Caret at the start of the text of the cell the operation ended in.
    let caret_line = first + line_of_row(at_row.min(table.rows() - 1));
    let target = &output[line_of_row(at_row.min(table.rows() - 1))];
    let caret_column = cell_range(target, at_col.min(table.cols() - 1))
        .map_or(0, |(start, _)| char_to_utf16(target, start));
    TableEdit {
        ok: true,
        changed: output.len() != original.len() || keep_before < output.len(),
        remove: false,
        first_line: first,
        last_line: end - 1,
        replacement: output.join("\n"),
        caret_line,
        caret_column,
        keep_before,
        keep_after,
    }
}

/// A command on several rows or columns at once (a selection of cells), as
/// one edit of the table's lines. `row` and `col` are where it starts, for
/// `rows` rows and `cols` columns:
/// - `RowAbove`, `RowBelow`: that many blank rows above/below `row`;
/// - `ColumnLeft`, `ColumnRight`: that many blank columns left/right of `col`;
/// - `DeleteRow`: the rows `row..row + rows`, except the header; deleting all
///   the others leaves one empty row;
/// - `DeleteColumn`: the columns `col..col + cols` (never all of them);
/// - `AlignNone`..`AlignRight`: the columns `col..col + cols`;
/// - `SetCell`: the rectangle of cells gets `arg`.
///
/// Anything else is `edit` on the one cell. Refused if any step is.
#[allow(clippy::too_many_arguments)]
pub fn edit_range(
    text: &str,
    line: usize,
    op: TableOp,
    row: usize,
    col: usize,
    rows: usize,
    cols: usize,
    arg: &str,
) -> TableEdit {
    let (rows, cols) = (rows.max(1), cols.max(1));
    // A pipe table takes the whole range in one step; an HTML table, one
    // row or column at a time (a step is (op, row, col, rows, cols)).
    let native = find_in(&text.split('\n').collect::<Vec<_>>(), line).is_some();
    let mut steps: Vec<(TableOp, usize, usize, usize, usize)> = Vec::new();
    match op {
        TableOp::SetCell => return edit_rect(text, line, op, row, col, rows, cols, arg),
        _ if native && op != TableOp::DeleteRow && matches!(
            op,
            TableOp::RowAbove
                | TableOp::RowBelow
                | TableOp::ColumnLeft
                | TableOp::ColumnRight
                | TableOp::DeleteColumn
                | TableOp::AlignNone
                | TableOp::AlignLeft
                | TableOp::AlignCenter
                | TableOp::AlignRight
        ) =>
        {
            return edit_rect(text, line, op, row, col, rows, cols, arg);
        }
        TableOp::RowAbove | TableOp::RowBelow => steps.extend((0..rows).map(|_| (op, row, col, 1, 1))),
        TableOp::ColumnLeft | TableOp::ColumnRight | TableOp::DeleteColumn => {
            steps.extend((0..cols).map(|_| (op, row, col, 1, 1)));
        }
        TableOp::AlignNone | TableOp::AlignLeft | TableOp::AlignCenter | TableOp::AlignRight => {
            steps.extend((0..cols).map(|c| (op, row, col + c, 1, 1)));
        }
        TableOp::DeleteRow => {
            let whole = info(text, line, 0);
            if !whole.found {
                return refused();
            }
            // The header stays; so does one row if all the others go.
            let first_deletable = if native { 1 } else { usize::from(!edit(text, line, op, 0, 0, "").ok) };
            let start = row.max(first_deletable);
            let end = (row + rows).min(whole.rows);
            if start >= end {
                return refused();
            }
            let all = start == first_deletable && end == whole.rows;
            // All but the first go, and that one is emptied.
            let from = start + usize::from(all);
            if from < end {
                if native {
                    steps.push((op, from, 0, end - from, 1));
                } else {
                    steps.extend((from..end).map(|_| (op, from, 0, 1, 1)));
                }
            }
            if all {
                if native {
                    steps.push((TableOp::SetCell, start, 0, 1, whole.cols));
                } else {
                    steps.extend((0..whole.cols).map(|c| (TableOp::SetCell, start, c, 1, 1)));
                }
            }
        }
        _ => return edit(text, line, op, row, col, arg),
    }

    let original: Vec<&str> = text.split('\n').collect();
    let mut current = text.to_string();
    let mut at = line;
    let mut span: Option<(usize, usize)> = None;
    let mut last: Option<TableEdit> = None;
    for (step, r, c, span_rows, span_cols) in steps {
        let result =
            edit_rect(&current, at, step, r, c, span_rows, span_cols, if step == TableOp::SetCell { "" } else { arg });
        if !result.ok || result.remove {
            return refused();
        }
        let now: Vec<&str> = current.split('\n').collect();
        let mut next: Vec<&str> = now[..result.first_line].to_vec();
        next.extend(result.replacement.split('\n'));
        next.extend(&now[result.last_line + 1..]);
        span.get_or_insert((result.first_line, result.last_line));
        at = result.first_line;
        current = next.join("\n");
        last = Some(result);
    }
    let (Some((first, end)), Some(last)) = (span, last) else {
        return refused();
    };
    let output: Vec<String> = last.replacement.split('\n').map(String::from).collect();
    let (keep_before, keep_after) = unchanged_ends(&original[first..=end], &output);
    TableEdit {
        ok: true,
        changed: keep_before < output.len() || output.len() != end + 1 - first,
        remove: false,
        first_line: first,
        last_line: end,
        replacement: last.replacement,
        caret_line: last.caret_line,
        caret_column: last.caret_column,
        keep_before,
        keep_after,
    }
}

/// How many lines at the start and at the end the old and the new lines of
/// a table have in common, leaving at least one of each between: only those
/// need replacing, and a realigned table is mostly as it was.
pub(super) fn unchanged_ends(old: &[&str], new: &[String]) -> (usize, usize) {
    let most = old.len().min(new.len()).saturating_sub(1);
    let before = old.iter().zip(new).take(most).take_while(|(a, b)| **a == b.as_str()).count();
    let after = old
        .iter()
        .rev()
        .zip(new.iter().rev())
        .take(most - before)
        .take_while(|(a, b)| **a == b.as_str())
        .count();
    if old.len() == new.len() && before == most && old[most] == new[most] {
        return (new.len(), 0); // Nothing changed.
    }
    (before, after)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pipe_table_budgets() {
        let make = |cols: usize, rows: usize| {
            format!("|{}\n|{}{}", " a   |".repeat(cols), " --- |".repeat(cols),
                "\n| a |".repeat(rows - 1))
        };
        for doc in [make(1001, 1), make(1000, 1001)] {
            assert!(!info(&doc, 0, 0).found);
            assert!(!run(&doc, 0, TableOp::RowBelow, 0, 0).ok);
        }
        let wide = make(1000, 1);
        assert!(info(&wide, 0, 0).found);
        assert!(!run(&wide, 0, TableOp::ColumnRight, 0, 0).ok);
        let half = make(500, 1);
        assert!(!edit_range(&half, 0, TableOp::ColumnRight, 0, 0, 1, 501, "").ok);
        assert!(!edit_range(&half, 0, TableOp::RowBelow, 0, 0, 2000, 1, "").ok);
        let row = format!("\n|{}", " a   |".repeat(200));
        let aligned = make(200, 1) + &row.repeat(249);
        assert!(info(&aligned, 0, 0).aligned);
        let large = info(&(aligned + &row), 0, 0);
        assert!(large.found && !large.aligned);
    }

    const T: &str = "| a   | b   |\n| --- | --- |\n| 1   | 2   |\n| 3   | 4   |";

    fn run(text: &str, line: usize, op: TableOp, row: usize, col: usize) -> TableEdit {
        edit(text, line, op, row, col, "")
    }

    #[test]
    fn html_conversion_renders_inline_markdown_and_alignment() {
        let doc = "| **b** | a \\| b |\n| :---: | --- |\n| x | y |";
        let r = run(doc, 0, TableOp::ToHtml, 0, 0);
        assert!(r.ok);
        assert_eq!(r.replacement, "<table>\n  <thead>\n    <tr>\n      <th align=\"center\"><strong>b</strong></th>\n      <th>a | b</th>\n    </tr>\n  </thead>\n  <tbody>\n    <tr>\n      <td align=\"center\">x</td>\n      <td>y</td>\n    </tr>\n  </tbody>\n</table>");
        assert_eq!((r.caret_line, r.caret_column), (3, 25));
        assert_eq!(cell(doc, 0, 0, 0).end_line, 0);
        assert!(!run("> | a |\n> |---|", 0, TableOp::ToHtml, 0, 0).ok);
        let r = run("| a |\n|---|", 0, TableOp::ToHtml, 0, 0);
        assert_eq!(r.replacement, "<table>\n  <thead>\n    <tr>\n      <th>a</th>\n    </tr>\n  </thead>\n</table>");
        let r = run("| [x](vn-task:0) ![a](VN-data:1) |\n|---|", 0, TableOp::ToHtml, 0, 0);
        assert!(r.replacement.contains("href=\"#\""));
        assert!(r.replacement.contains("src=\"#\""));
    }

    #[test]
    fn available_matches_pipe_edit_rules() {
        for doc in [T, "| a |\n|---|", "> | a | b |\n> |---|---|\n> | 1 | 2 |"] {
            let t = info(doc, 0, 0);
            for row in 0..t.rows {
                for col in 0..t.cols {
                    let c = cell(doc, 0, row, col);
                    let i = info(doc, c.line, c.start);
                    for repr in 0..=TableOp::ToPipe.repr {
                        let op = TableOp { repr };
                        let accepted = edit(doc, 0, op, row, col, "").ok;
                        assert_eq!(i.available & bit(op) != 0, accepted && (op != TableOp::Realign || !i.aligned), "{op:?} {row} {col}");
                    }
                }
            }
        }
    }

    #[test]
    fn finds_the_table_around_a_line() {
        let doc = format!("intro\n\n{T}\n\nafter");
        assert_eq!(find(&doc, 2), Some((2, 6)));
        assert_eq!(find(&doc, 5), Some((2, 6)));
        assert_eq!(find(&doc, 0), None);
        assert_eq!(find(&doc, 7), None);
    }

    #[test]
    fn latex_algorithms_hold_no_tables() {
        // Code that shows how one starts is not one.
        let doc = "    \\begin{algorithm}\n\n|b|\n|-|\n";
        assert_eq!(find(doc, 2), Some((2, 4)));
        let doc = "\\begin{algorithm}\n|a|\n|-|\n\\end{algorithm}\n|b|\n|-|\n";
        assert_eq!(find(doc, 1), None);
        assert_eq!(find(doc, 4), Some((4, 6)));
    }

    #[test]
    fn code_fences_hold_no_tables() {
        let doc = "```\n| a | b |\n|---|---|\n| 1 | 2 |\n```\n";
        assert_eq!(find(doc, 2), None);
    }

    #[test]
    fn info_gives_row_column_and_alignment() {
        let doc = "x\n| a | b |\n| :-: | --: |\n| 1 | 2 |";
        // Column 8 is inside the second cell of the last line.
        let i = info(doc, 3, 8);
        assert!(i.found);
        assert_eq!((i.first_line, i.last_line, i.rows, i.cols), (1, 3, 2, 2));
        assert_eq!((i.row, i.col, i.alignment), (1, 1, 3));
        assert!(!i.aligned);
        // The delimiter line counts as the header.
        assert_eq!(info(doc, 2, 0).row, 0);
        assert!(!info("plain", 0, 0).found);
    }

    #[test]
    fn long_tables_are_not_checked_for_alignment() {
        // ALIGNED_CHECK_MAX lines in all: the header, its delimiter and the rows.
        let mut doc = String::from("| a | b |\n|---|---|\n");
        for _ in 0..ALIGNED_CHECK_MAX - 2 {
            doc.push_str("| 1 | 2 |\n");
        }
        let short = run(&doc, 0, TableOp::Realign, 0, 0).replacement;
        assert!(info(&short, 0, 0).aligned);
        assert_eq!(info(&short, 0, 0).rows, ALIGNED_CHECK_MAX - 1);
        let long = format!("{short}\n| 1   | 2   |");
        assert!(!info(&long, 0, 0).aligned);
        assert_eq!(info(&long, 0, 0).rows, ALIGNED_CHECK_MAX);
    }

    #[test]
    fn column_is_clamped_outside_the_pipes() {
        let doc = "  | a | b |  \n|---|---|\n";
        assert_eq!(info(doc, 0, 0).col, 0);
        assert_eq!(info(doc, 0, 13).col, 1);
    }

    #[test]
    fn cell_spans_use_utf16_columns() {
        let doc = "| 😀 | b |\n|---|---|\n";
        let c = cell(doc, 0, 0, 1);
        assert!(c.found);
        assert_eq!(c.text, "b");
        // "| 😀 | " is 7 UTF-16 units.
        assert_eq!((c.line, c.start, c.end), (0, 7, 8));
        assert!(!cell(doc, 0, 0, 2).found);
        assert!(!cell(doc, 0, 5, 0).found);
    }

    #[test]
    fn empty_cells_give_the_spot_for_text() {
        let c = cell("|   |\n|---|\n", 0, 0, 0);
        assert!(c.found);
        assert_eq!((c.start, c.end), (2, 2));
    }

    #[test]
    fn rows_are_inserted_and_deleted() {
        let r = run(T, 2, TableOp::RowBelow, 1, 0);
        assert_eq!(
            r.replacement,
            "| a   | b   |\n| --- | --- |\n| 1   | 2   |\n|     |     |\n| 3   | 4   |"
        );
        assert_eq!((r.caret_line, r.caret_column), (3, 2));
        // A row above the header cannot be.
        assert!(!run(T, 0, TableOp::RowAbove, 0, 0).ok);
        let r = run(T, 2, TableOp::RowAbove, 1, 1);
        assert!(r.replacement.contains("| 1   | 2   |\n"));
        assert_eq!((r.caret_line, r.caret_column), (2, 8));
        let r = run(T, 3, TableOp::DeleteRow, 2, 0);
        assert_eq!(r.replacement, "| a   | b   |\n| --- | --- |\n| 1   | 2   |");
        assert_eq!(r.caret_line, 2);
        assert!(!run(T, 0, TableOp::DeleteRow, 0, 0).ok);
    }

    fn range(text: &str, op: TableOp, row: usize, col: usize, rows: usize, cols: usize) -> TableEdit {
        edit_range(text, 0, op, row, col, rows, cols, "")
    }

    /// The lines of the table after `edit` replaced the lines it names.
    fn applied(text: &str, edit: &TableEdit) -> String {
        let lines: Vec<&str> = text.split('\n').collect();
        let mut out: Vec<&str> = lines[..edit.first_line].to_vec();
        out.extend(edit.replacement.split('\n'));
        out.extend(&lines[edit.last_line + 1..]);
        out.join("\n")
    }

    const WIDE: &str =
        "| a   | b   | c   |\n| --- | --- | --- |\n| 1   | 2   | 3   |\n| 4   | 5   | 6   |\n| 7   | 8   | 9   |";

    #[test]
    fn several_rows_and_columns_are_inserted_at_once() {
        let r = range(WIDE, TableOp::RowBelow, 1, 0, 2, 1);
        assert_eq!(
            applied(WIDE, &r),
            "| a   | b   | c   |\n| --- | --- | --- |\n| 1   | 2   | 3   |\n|     |     |     |\n|     |     |     |\n| 4   | 5   | 6   |\n| 7   | 8   | 9   |"
        );
        let r = range(WIDE, TableOp::RowAbove, 2, 0, 2, 1);
        assert_eq!(applied(WIDE, &r).split('\n').count(), 7);
        assert!(applied(WIDE, &r).contains("| 1   | 2   | 3   |\n|     |     |     |\n|     |     |     |\n| 4 "));
        assert!(!range(WIDE, TableOp::RowAbove, 0, 0, 2, 1).ok);
        let r = range(WIDE, TableOp::ColumnRight, 0, 1, 1, 2);
        assert_eq!(applied(WIDE, &r).split('\n').next().unwrap().matches('|').count(), 6);
        assert!(applied(WIDE, &r).starts_with("| a   | b   |     |     | c   |"));
        let r = range(WIDE, TableOp::ColumnLeft, 0, 0, 1, 2);
        assert!(applied(WIDE, &r).starts_with("|     |     | a   | b   | c   |"));
    }

    #[test]
    fn several_rows_and_columns_are_deleted_at_once() {
        let r = range(WIDE, TableOp::DeleteRow, 2, 0, 2, 1);
        assert_eq!(applied(WIDE, &r), "| a   | b   | c   |\n| --- | --- | --- |\n| 1   | 2   | 3   |");
        // The header is skipped.
        let r = range(WIDE, TableOp::DeleteRow, 0, 0, 3, 1);
        assert_eq!(applied(WIDE, &r), "| a   | b   | c   |\n| --- | --- | --- |\n| 7   | 8   | 9   |");
        assert!(!range(WIDE, TableOp::DeleteRow, 0, 0, 1, 1).ok);
        // All the body rows: one empty row stays.
        let r = range(WIDE, TableOp::DeleteRow, 1, 0, 9, 1);
        assert_eq!(applied(WIDE, &r), "| a   | b   | c   |\n| --- | --- | --- |\n|     |     |     |");
        let r = range(WIDE, TableOp::DeleteColumn, 0, 0, 1, 2);
        assert_eq!(applied(WIDE, &r), "| c   |\n| --- |\n| 3   |\n| 6   |\n| 9   |");
        assert!(!range(WIDE, TableOp::DeleteColumn, 0, 0, 1, 3).ok);
    }

    #[test]
    fn a_range_is_aligned_and_cleared() {
        let r = range(WIDE, TableOp::AlignRight, 0, 1, 1, 2);
        assert_eq!(applied(WIDE, &r).split('\n').nth(1).unwrap(), "| --- | --: | --: |");
        let r = range(WIDE, TableOp::SetCell, 1, 1, 2, 2);
        assert_eq!(
            applied(WIDE, &r),
            "| a   | b   | c   |\n| --- | --- | --- |\n| 1   |     |     |\n| 4   |     |     |\n| 7   | 8   | 9   |"
        );
        // Only the lines that changed are marked.
        assert_eq!((r.keep_before, r.keep_after), (2, 1));
        // A rectangle past the table's end stops at the end.
        let r = range(WIDE, TableOp::SetCell, 3, 2, 5, 5);
        assert!(applied(WIDE, &r).ends_with("| 4   | 5   | 6   |\n| 7   | 8   |     |"));
        // Nothing to change.
        let r = range(WIDE, TableOp::Realign, 0, 0, 3, 3);
        assert!(r.ok && !r.changed);
    }

    #[test]
    fn columns_are_inserted_deleted_and_moved() {
        let r = run(T, 0, TableOp::ColumnRight, 0, 0);
        assert_eq!(
            r.replacement,
            "| a   |     | b   |\n| --- | --- | --- |\n| 1   |     | 2   |\n| 3   |     | 4   |"
        );
        assert_eq!(r.caret_column, 8);
        let r = run(T, 0, TableOp::ColumnLeft, 0, 1);
        assert!(r.replacement.starts_with("| a   |     | b   |"));
        let r = run(T, 0, TableOp::DeleteColumn, 0, 0);
        assert_eq!(r.replacement, "| b   |\n| --- |\n| 2   |\n| 4   |");
        assert!(!run(&r.replacement, 0, TableOp::DeleteColumn, 0, 0).ok);
        let r = run(T, 0, TableOp::ColumnBefore, 0, 1);
        assert!(r.replacement.starts_with("| b   | a   |"));
        assert!(!run(T, 0, TableOp::ColumnBefore, 0, 0).ok);
        assert!(!run(T, 0, TableOp::ColumnAfter, 0, 1).ok);
    }

    #[test]
    fn rows_move_but_the_header_stays() {
        let r = run(T, 3, TableOp::RowUp, 2, 0);
        assert_eq!(r.replacement, "| a   | b   |\n| --- | --- |\n| 3   | 4   |\n| 1   | 2   |");
        assert_eq!(r.caret_line, 2);
        assert!(!run(T, 2, TableOp::RowUp, 1, 0).ok);
        assert!(!run(T, 3, TableOp::RowDown, 2, 0).ok);
        assert!(run(T, 2, TableOp::RowDown, 1, 0).ok);
    }

    #[test]
    fn alignment_is_set_per_column() {
        let r = run(T, 0, TableOp::AlignRight, 0, 1);
        assert_eq!(r.replacement, "| a   |   b |\n| --- | --: |\n| 1   |   2 |\n| 3   |   4 |");
        let r = run(T, 0, TableOp::AlignCenter, 0, 0);
        assert!(r.replacement.contains("| :-: | --- |"));
        let r = run(&r.replacement, 0, TableOp::AlignNone, 0, 0);
        assert_eq!(r.replacement, T);
        assert!(run(T, 0, TableOp::Realign, 0, 0).ok && !run(T, 0, TableOp::Realign, 0, 0).changed);
    }

    #[test]
    fn sorting_is_numeric_for_numbers_and_stable() {
        let doc = "| n | s |\n|---|---|\n| 10 | b |\n| 9 | B |\n| 2 | a |";
        let r = run(doc, 0, TableOp::SortAscending, 0, 0);
        assert_eq!(
            r.replacement,
            "| n   | s   |\n| --- | --- |\n| 2   | a   |\n| 9   | B   |\n| 10  | b   |"
        );
        let r = run(doc, 0, TableOp::SortDescending, 0, 1);
        assert!(r.replacement.ends_with("| 2   | a   |"));
        // Text sorts without regard to case; equal ones keep their order.
        let at = r.replacement.find("| 10").unwrap();
        assert!(at < r.replacement.find("| 9").unwrap());
    }

    #[test]
    fn transposing_swaps_rows_and_columns() {
        let r = run(T, 0, TableOp::Transpose, 0, 0);
        assert_eq!(r.replacement, "| a   | 1   | 3   |\n| --- | --- | --- |\n| b   | 2   | 4   |");
    }

    #[test]
    fn setting_a_cell_keeps_it_on_one_line_with_pipes_escaped() {
        let r = edit(T, 0, TableOp::SetCell, 1, 0, "x | y\nz");
        assert_eq!(r.replacement.lines().nth(2).unwrap(), "| x \\| y<br>z | 2   |");
        let r = edit(T, 0, TableOp::SetCell, 1, 0, "a\\|b");
        assert!(r.replacement.contains("| a\\|b | 2"));
        let r = edit(T, 0, TableOp::SetCell, 0, 0, "");
        assert!(r.replacement.starts_with("|     | b   |"));
    }

    #[test]
    fn short_and_long_rows_are_made_even() {
        let doc = "| a | b |\n|---|---|\n| 1 |\n| 1 | 2 | 3 |";
        let r = run(doc, 0, TableOp::Realign, 0, 0);
        assert_eq!(
            r.replacement,
            "| a   | b   |\n| --- | --- |\n| 1   |     |\n| 1   | 2   |"
        );
    }

    #[test]
    fn quoted_and_listed_tables_keep_their_prefix() {
        let doc = "> | a | b |\n> |---|---|\n> | 1 | 2 |";
        let r = run(doc, 2, TableOp::RowBelow, 1, 0);
        assert!(r.replacement.ends_with("> | 1   | 2   |\n> |     |     |"), "{}", r.replacement);
        let doc = "- | a | b |\n  |---|---|\n  | 1 | 2 |";
        let r = run(doc, 0, TableOp::RowBelow, 0, 0);
        assert_eq!(
            r.replacement,
            "- | a   | b   |\n  | --- | --- |\n  |     |     |\n  | 1   | 2   |"
        );
    }

    #[test]
    fn only_the_changed_lines_are_marked_for_replacing() {
        // A cell no wider than its column changes one line.
        let r = edit(T, 0, TableOp::SetCell, 1, 0, "9");
        assert_eq!((r.keep_before, r.keep_after), (2, 1));
        // A wider one, every line (the column widens).
        let r = edit(T, 0, TableOp::SetCell, 1, 0, "wider");
        assert_eq!((r.keep_before, r.keep_after), (0, 0));
        // Inserted and deleted rows: the lines around them are kept, and at
        // least one line of the old and the new table is replaced.
        let r = run(T, 2, TableOp::RowBelow, 1, 0);
        assert_eq!((r.keep_before, r.keep_after), (3, 0));
        let r = run(T, 3, TableOp::DeleteRow, 2, 0);
        assert_eq!((r.keep_before, r.keep_after), (2, 0));
        let r = run(T, 3, TableOp::RowBelow, 2, 0);
        assert_eq!((r.keep_before, r.keep_after), (3, 0));
        // Nothing changed: all kept.
        let r = run(T, 0, TableOp::Realign, 0, 0);
        assert!(!r.changed);
        assert_eq!(r.keep_before, 4);
    }


    #[test]
    fn deleting_the_table_removes_its_lines() {
        let r = run(T, 1, TableOp::DeleteTable, 0, 0);
        assert!(r.ok && r.remove);
        assert_eq!((r.first_line, r.last_line), (0, 3));
    }

    #[test]
    fn nothing_changes_outside_tables() {
        assert!(!run("just text", 0, TableOp::Realign, 0, 0).ok);
    }
}
