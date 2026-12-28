//! Foldable sections: `<details>` with a `<summary>`, in raw HTML blocks.
//!
//! CommonMark ends such an HTML block at the first blank line, so a section
//! with Markdown in it is a block that opens it, blocks of its own, and a
//! block that closes it. Several tags can share one HTML block, though
//! (`</details>` right above the next `<details>`, a section written without
//! blank lines), so `split` cuts a block at line boundaries into pieces that
//! each open, close or hold one section, or are the HTML between them. Which
//! piece closes which is found over the whole document by the app
//! (`folding::detailsSections`): a piece says only what is in it.
//!
//! What cannot be cut cleanly (no summary, tags that share a line in odd
//! ways, a table or list that a cut would tear apart) is left as it is: it
//! shows open, as any raw HTML does.

use std::ops::Range;

use crate::html_table::{Tag, tags};
use crate::md;

/// More tags than this in one block: left as it is.
const MAX_SECTIONS: usize = 500;

#[derive(Clone, Debug, PartialEq)]
pub(crate) enum Part {
    /// HTML between sections.
    Html,
    /// `<details><summary>...</summary>`, and what starts on its last line.
    Opens {
        open: bool,
        summary: Range<usize>,
        rest: Range<usize>,
    },
    /// That many `</details>`, and what is before them on their line.
    Closes { count: usize, before: Range<usize> },
    /// A section from its first tag to its last, all in this piece.
    Whole {
        open: bool,
        summary: Range<usize>,
        rest: Range<usize>,
    },
}

/// Lines of the block (from its first, the last included) and what they are.
#[derive(Clone, Debug, PartialEq)]
pub(crate) struct Piece {
    pub first_line: usize,
    pub last_line: usize,
    /// The bytes of those lines, without the last line break.
    pub range: Range<usize>,
    pub part: Part,
}

#[derive(Clone, Debug)]
struct Item {
    range: Range<usize>,
    /// The `<details>` it starts with; none for a `</details>`.
    opens: Option<(bool, Range<usize>)>,
    /// The item that closes it, in this block.
    end: Option<usize>,
}

/// Containers that show nothing of their own: alone they are no content.
fn is_plain(name: &str) -> bool {
    matches!(name, "p" | "div" | "span" | "center" | "section" | "article" | "br")
}

/// Tags that need no end tag, or that Qt closes by itself.
fn is_loose(name: &str) -> bool {
    matches!(name, "p" | "br" | "hr" | "img" | "input" | "source" | "wbr" | "col" | "li" | "dt" | "dd")
}

/// Whether the bytes of `range` show something: text (outside of tags and
/// comments) or a tag other than a plain container.
fn is_visible(html: &str, tags: &[Tag], range: &Range<usize>) -> bool {
    let from = tags.partition_point(|t| t.range.start < range.start);
    let mut at = range.start;
    for tag in &tags[from..] {
        if tag.range.start >= range.end {
            break;
        }
        if !is_plain(&tag.name) || shows_text(&html[at..tag.range.start]) {
            return true;
        }
        at = tag.range.end;
    }
    at < range.end && shows_text(&html[at..range.end])
}

/// Whether there is anything but white space and comments.
fn shows_text(mut text: &str) -> bool {
    loop {
        text = text.trim_start();
        let Some(comment) = text.strip_prefix("<!--") else {
            return !text.is_empty();
        };
        match comment.find("-->") {
            Some(end) => text = &comment[end + 3..],
            None => return false,
        }
    }
}

/// The section tags of the block; `None` if it has none, or a `<details>`
/// without a summary right after it.
fn items(html: &str, tags: &[Tag]) -> Option<Vec<Item>> {
    let mut items: Vec<Item> = Vec::new();
    let mut open = Vec::new();
    let mut i = 0;
    while i < tags.len() {
        let tag = &tags[i];
        i += 1;
        if tag.name != "details" {
            continue;
        }
        if tag.end {
            if let Some(start) = open.pop() {
                let start: usize = start;
                items[start].end = Some(items.len());
            }
            items.push(Item {
                range: tag.range.clone(),
                opens: None,
                end: None,
            });
        } else {
            let first = tags.get(i).filter(|t| t.name == "summary" && !t.end)?;
            if shows_text(&html[tag.range.end..first.range.start]) {
                return None;
            }
            i += 1;
            let length = tags[i..].iter().position(|t| matches!(t.name.as_str(), "summary" | "details"))?;
            let last = &tags[i + length];
            if last.name != "summary" || !last.end {
                return None;
            }
            i += length + 1;
            open.push(items.len());
            items.push(Item {
                range: tag.range.start..last.range.end,
                opens: Some((
                    tag.attrs.iter().any(|a| a.name == "open"),
                    first.range.end..last.range.start,
                )),
                end: None,
            });
        }
        if items.len() > MAX_SECTIONS {
            return None;
        }
    }
    (!items.is_empty()).then_some(items)
}

/// The pieces of an HTML block, covering all of its lines in order; `None`
/// if it has no foldable section, or none that can be told apart.
pub(crate) fn split(html: &str) -> Option<Vec<Piece>> {
    let has_tag = |html: &str| {
        html.as_bytes()
            .windows(7)
            .any(|w| w.eq_ignore_ascii_case(b"details"))
    };
    if !has_tag(html) {
        return None;
    }
    let html = html.trim_end_matches(['\n', '\r']);
    let tags = tags(html);
    let items = items(html, &tags)?;
    let starts = md::line_starts(html);
    // Sections kept in one piece because a cut in them is not clean.
    let mut whole = vec![false; items.len()];
    loop {
        match pieces(html, &tags, &items, &starts, &whole) {
            Ok(pieces) => return Some(pieces),
            Err(at) => {
                // The outermost section the trouble is in, unless it is in
                // one piece already.
                let around = (0..items.len()).find(|&i| {
                    items[i].end.is_some_and(|end| items[i].range.start <= at && at < items[end].range.end)
                })?;
                if std::mem::replace(&mut whole[around], true) {
                    return None;
                }
            }
        }
    }
}

struct Draft {
    /// From its first byte to its last that is not white space.
    range: Range<usize>,
    part: Part,
}

/// The pieces, or the byte where a cut would tear something apart.
fn pieces(html: &str, tags: &[Tag], items: &[Item], starts: &[usize], whole: &[bool]) -> Result<Vec<Piece>, usize> {
    let line_of = |at: usize| starts.partition_point(|&s| s <= at) - 1;
    let mut drafts: Vec<Draft> = Vec::new();
    // Adds a piece, joined to the one before if they share a line.
    let mut add = |range: Range<usize>, part: Part| -> Result<(), usize> {
        let Some(last) = drafts.last_mut().filter(|d| line_of(d.range.end - 1) == line_of(range.start)) else {
            drafts.push(Draft { range, part });
            return Ok(());
        };
        let joined = match (&last.part, part) {
            (Part::Opens { open, summary, .. }, Part::Html) => Part::Opens {
                open: *open,
                summary: summary.clone(),
                rest: range.clone(),
            },
            (Part::Html, Part::Closes { count, .. }) => Part::Closes {
                count,
                before: last.range.clone(),
            },
            (Part::Closes { count, before }, Part::Closes { count: more, .. }) => Part::Closes {
                count: count + more,
                before: before.clone(),
            },
            // (One that ends on the line it starts on, or on that of what
            // follows it there: a section in one piece.)
            _ => return Err(range.start),
        };
        last.part = joined;
        last.range.end = range.end;
        Ok(())
    };
    let trimmed = |range: Range<usize>| {
        let text = &html[range.clone()];
        let start = range.start + (text.len() - text.trim_start().len());
        start..start.max(range.start + text.trim_end().len())
    };
    let mut at = 0;
    let mut i = 0;
    while i <= items.len() {
        let next = items.get(i).map_or(html.len(), |item| item.range.start);
        let between = trimmed(at..next);
        if is_visible(html, tags, &between) {
            add(between, Part::Html)?;
        }
        let Some(item) = items.get(i) else { break };
        match (&item.opens, item.end) {
            (Some((open, summary)), Some(end)) if whole[i] => {
                let rest = trimmed(item.range.end..items[end].range.start);
                at = items[end].range.end;
                add(
                    item.range.start..at,
                    Part::Whole {
                        open: *open,
                        summary: summary.clone(),
                        rest,
                    },
                )?;
                i = end + 1;
                continue;
            }
            (Some((open, summary)), _) => add(
                item.range.clone(),
                Part::Opens {
                    open: *open,
                    summary: summary.clone(),
                    rest: item.range.end..item.range.end,
                },
            )?,
            (None, _) => add(
                item.range.clone(),
                Part::Closes {
                    count: 1,
                    before: item.range.start..item.range.start,
                },
            )?,
        }
        at = item.range.end;
        i += 1;
    }
    check_cuts(html, tags, items, &drafts)?;

    // The lines between two pieces (empty containers, comments) go with the
    // one that opens a section above them, else with the one below.
    let mut result: Vec<Piece> = Vec::with_capacity(drafts.len());
    let count = drafts.len();
    let mut first_line = 0;
    let firsts: Vec<usize> = drafts.iter().map(|d| line_of(d.range.start)).collect();
    for (k, draft) in drafts.into_iter().enumerate() {
        let last_line = if k + 1 == count {
            starts.len() - 1
        } else if matches!(draft.part, Part::Opens { .. }) {
            firsts[k + 1] - 1
        } else {
            line_of(draft.range.end - 1)
        };
        let end = starts.get(last_line + 1).copied().unwrap_or(html.len());
        let end = starts[first_line] + html[starts[first_line]..end].trim_end_matches(['\n', '\r']).len();
        result.push(Piece {
            first_line,
            last_line,
            range: starts[first_line]..end,
            part: draft.part,
        });
        first_line = last_line + 1;
    }
    Ok(result)
}

/// An element that starts in one piece and ends in another shows as two
/// halves then: that does for empty containers, not for content.
fn check_cuts(html: &str, tags: &[Tag], items: &[Item], drafts: &[Draft]) -> Result<(), usize> {
    let piece_of = |at: usize| {
        let k = drafts.partition_point(|d| d.range.end <= at);
        drafts.get(k).filter(|d| d.range.start <= at).map(|_| k)
    };
    let in_item = |at: usize| {
        let k = items.partition_point(|i| i.range.end <= at);
        items.get(k).is_some_and(|i| i.range.start <= at)
    };
    let shows = |piece: Option<usize>| {
        piece.is_some_and(|k| match &drafts[k].part {
            Part::Html | Part::Whole { .. } => true,
            Part::Opens { rest, .. } => is_visible(html, tags, rest),
            Part::Closes { before, .. } => is_visible(html, tags, before),
        })
    };
    let mut open: Vec<(&str, Option<usize>)> = Vec::new();
    for tag in tags {
        let piece = piece_of(tag.range.start);
        if is_loose(&tag.name)
            || in_item(tag.range.start)
            || piece.is_some_and(|k| matches!(drafts[k].part, Part::Whole { .. }))
        {
            continue;
        }
        if !tag.end {
            open.push((&tag.name, piece));
        } else if let Some(k) = open.iter().rposition(|(name, _)| *name == tag.name) {
            let from = open[k].1;
            open.truncate(k);
            if from != piece && (shows(from) || shows(piece)) {
                return Err(tag.range.start);
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Each piece as its lines and a word: `0-1 + A` opens section A (`+*`
    /// one with `open`), `2 x` is HTML, `3 -` closes one, `= A` is whole.
    fn cut(html: &str) -> Vec<String> {
        let Some(pieces) = split(html) else {
            return Vec::new();
        };
        // All lines, in order.
        assert_eq!(pieces[0].first_line, 0);
        for pair in pieces.windows(2) {
            assert_eq!(pair[0].last_line + 1, pair[1].first_line);
        }
        assert_eq!(pieces.last().unwrap().last_line, html.trim_end().lines().count() - 1);
        pieces
            .iter()
            .map(|p| {
                let lines = if p.first_line == p.last_line {
                    p.first_line.to_string()
                } else {
                    format!("{}-{}", p.first_line, p.last_line)
                };
                let star = |open: &bool| if *open { "*" } else { "" };
                let with = |r: &Range<usize>| if r.is_empty() { String::new() } else { format!(" [{}]", &html[r.clone()]) };
                match &p.part {
                    Part::Html => format!("{lines} {}", &html[p.range.clone()]),
                    Part::Opens { open, summary, rest } => {
                        format!("{lines} +{} {}{}", star(open), &html[summary.clone()], with(rest))
                    }
                    Part::Closes { count, before } => format!("{lines} {}{}", "-".repeat(*count), with(before)),
                    Part::Whole { open, summary, rest } => {
                        format!("{lines} ={} {}{}", star(open), &html[summary.clone()], with(rest))
                    }
                }
            })
            .collect()
    }

    #[test]
    fn the_usual_form() {
        assert_eq!(cut("<details>\n<summary>A</summary>"), ["0-1 + A"]);
        assert_eq!(cut("<details><summary>A <b>b</b></summary>\n"), ["0 + A <b>b</b>"]);
        assert_eq!(cut("<DETAILS open class='x'>\n  <Summary>A</Summary>"), ["0-1 +* A"]);
        assert_eq!(cut("<details open=\"\"><summary>A</summary>"), ["0 +* A"]);
        assert_eq!(cut("</details>\n"), ["0 -"]);
        // Empty containers around the Markdown, as many documents have them.
        assert_eq!(cut("<details>\n<summary>A</summary>\n<p>"), ["0-2 + A"]);
        assert_eq!(cut("</p>\n</details>"), ["0-1 -"]);
        assert_eq!(cut("<details><summary>A</summary><br>"), ["0 + A"]);
        assert_eq!(cut("<details>\n<!-- c --><summary>A</summary>"), ["0-1 + A"]);
    }

    #[test]
    fn several_in_one_block() {
        assert_eq!(cut("</details>\n<details>\n<summary>B</summary>"), ["0 -", "1-2 + B"]);
        assert_eq!(cut("</details>\n</details>"), ["0 -", "1 -"]);
        assert_eq!(cut("</details></details>"), ["0 --"]);
        assert_eq!(
            cut("<details>\n<summary>A</summary>\n<details>\n<summary>B</summary>\ntext\n</details>\n</details>\nafter"),
            ["0-1 + A", "2-3 + B", "4 text", "5 -", "6 -", "7 after"]
        );
        // Text on the lines of the tags.
        assert_eq!(cut("<details><summary>A</summary>one\ntwo</details>"), ["0-1 = A [one\ntwo]"]);
        assert_eq!(cut("<details><summary>A</summary>one</details>"), ["0 = A [one]"]);
        assert_eq!(cut("<details open><summary>A</summary></details>"), ["0 =* A"]);
        assert_eq!(
            cut("<details><summary>A</summary><details><summary>B</summary>x</details></details>"),
            ["0 = A [<details><summary>B</summary>x</details>]"]
        );
    }

    #[test]
    fn content_is_not_torn_apart() {
        // A list or a table that holds the section: only as a whole.
        assert!(cut("<table><tr><td>\n<details>\n<summary>A</summary>\nx\n</details>\n</td></tr></table>").is_empty());
        assert!(cut("<ul>\n<li>a\n<details><summary>A</summary>\nx\n</details>\n</li>\n</ul>").is_empty());
        // One in it is cut with it, not in it.
        assert_eq!(
            cut("<details>\n<summary>A</summary>\n<table><tr><td>\nx\n</td></tr></table>\n</details>"),
            ["0-1 + A", "2-4 <table><tr><td>\nx\n</td></tr></table>", "5 -"]
        );
        // An element that starts on the summary's line goes with it to its end.
        assert_eq!(
            cut("<details><summary>A</summary><b>one\ntwo</b>\n</details>"),
            ["0-1 + A [<b>one\ntwo</b>]", "2 -"]
        );
        // Plain containers may be cut.
        assert_eq!(
            cut("<div align=\"center\">\n<details>\n<summary>A</summary>\nx\n</details>\n</div>"),
            ["0-2 + A", "3 x", "4-5 -"]
        );
    }

    #[test]
    fn what_is_not_a_section_is_left_alone() {
        for html in [
            "<div>details</div>",
            "<details>",
            "<details>\ntext\n</details>",
            "<details>text<summary>A</summary>",
            "<details><summary>A",
            "<details><summary>A<details></summary>",
            "<!-- <details><summary>A</summary> -->",
            "</details> after",
            "<details><summary>A</summary>x</details> after",
            "<summary>A</summary>",
        ] {
            assert!(cut(html).is_empty(), "{html}");
        }
        let many = "</details>\n".repeat(MAX_SECTIONS + 1);
        assert!(split(&many).is_none());
        // Sections all on one line, each tried whole: still quick.
        let line = "<details><summary>A</summary><b>x\n</b></details>".repeat(200);
        split(&line);
    }
}
