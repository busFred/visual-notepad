//! LaTeX algorithms written straight in the text. They show as plain text;
//! the app offers to put them in a code block, where they are typeset.

use comrak::nodes::{NodeHtmlBlock, NodeValue};
use comrak::{Arena, parse_document};

use crate::ffi::BareAlgorithm;
use crate::md;

/// The top-level algorithms outside code blocks, in order, as Format Document
/// reads them. One that is not closed is left out: where it ends is a guess.
pub fn bare(markdown: &str) -> Vec<BareAlgorithm> {
    let lines: Vec<&str> = markdown.split('\n').collect();
    let start = |line: &str| NodeHtmlBlock::latex_start(line.trim_start());
    // Most texts have none: no need to parse those.
    if !lines.iter().any(|line| start(line).is_some()) {
        return Vec::new();
    }
    let mut options = md::options(true, false);
    options.extension.latex_algorithms = true;
    let arena = Arena::new();
    let root = parse_document(&arena, markdown, &options);
    let inner = NodeHtmlBlock::latex_start("\\begin{algorithmic}");
    let mut found = Vec::new();
    for node in root.children() {
        let NodeValue::HtmlBlock(block) = &node.data().value else {
            continue;
        };
        if !block.is_latex() {
            continue;
        }
        let (first, last) = md::line_range(node);
        let Some(own) = lines.get(first..=last) else {
            continue;
        };
        // Only `algorithmic` goes inside another: any other start in it means
        // that this one is not closed and took the end of the next one.
        let took_next = own[1..]
            .iter()
            .filter_map(|line| start(line))
            .any(|kind| Some(kind) != inner || Some(block.block_type) == inner);
        if took_next || !NodeHtmlBlock::latex_end(block.block_type, own[own.len() - 1]) {
            continue;
        }
        found.push(BareAlgorithm {
            first_line: first,
            last_line: last,
            fence: own.iter().map(|line| longest_run(line)).max().unwrap_or(0).max(2) + 1,
        });
    }
    found
}

/// The longest run of backticks in a line.
fn longest_run(line: &str) -> usize {
    line.split(|c| c != '`').map(str::len).max().unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn found(markdown: &str) -> Vec<(usize, usize, usize)> {
        bare(markdown).iter().map(|a| (a.first_line, a.last_line, a.fence)).collect()
    }

    #[test]
    fn finds_every_kind_at_the_top_level() {
        assert_eq!(
            found("Text\n\\begin{algorithm}[H]\n\\begin{algorithmic}\n\\STATE a\n\n# b\n\\end{algorithmic}\n\\end{algorithm} \nText\n\n\\begin{algorithm*}\n\\end{algorithm*}\n\\begin{algorithm2e}\n\\end{algorithm2e}\n  \\begin{algorithmic}[1]\n\\end{algorithmic}"),
            [(1, 7, 3), (10, 11, 3), (12, 13, 3), (14, 15, 3)]
        );
        assert_eq!(found("---\na: b\n---\n- item\n\\begin{algorithm}\n\\end{algorithm}\n"), [(4, 5, 3)]);
    }

    #[test]
    fn leaves_the_others_out() {
        for doc in [
            "",
            "Text about \\begin{algorithm} here.\n",
            "The\n\\begin{algorithm} environment.\n",
            "```pseudocode\n\\begin{algorithm}\n\\end{algorithm}\n```\n",
            "~~~\n\\begin{algorithm}\n\\end{algorithm}\n~~~\n",
            "    \\begin{algorithm}\n    \\end{algorithm}\n",
            "- \\begin{algorithm}\n  \\end{algorithm}\n",
            "> \\begin{algorithm}\n> \\end{algorithm}\n",
            "<!--\n\\begin{algorithm}\n\\end{algorithm}\n-->\n",
            // Not closed.
            "\\begin{algorithm}\n\\STATE a\n\nText\n",
            "\\begin{algorithm}\n% \\end{algorithm}\n",
            "\\begin{algorithm}",
            // Not closed, before one that is.
            "\\begin{algorithm}\n\nText\n\n\\begin{algorithm}\n\\end{algorithm}\n",
        ] {
            assert_eq!(found(doc), [], "{doc}");
        }
        // One after it that is closed counts by itself.
        assert_eq!(found("\\begin{algorithm}\n\\end{algorithm}\n\n\\begin{algorithm}\n\\STATE\n"), [(0, 1, 3)]);
    }

    #[test]
    fn ends_outside_comments() {
        for line in ["% \\end{algorithm}", "a % \\end{algorithm}", "\\\\end{algorithm}", "\\end{algorithmic}"] {
            let doc = format!("\\begin{{algorithm}}\n\\STATE a\n{line}\n\n# b\n\\end{{algorithm}}\n\nText\n");
            assert_eq!(found(&doc), [(0, 5, 3)], "{line}");
        }
        assert_eq!(found("\\begin{algorithm}\n\\STATE 5\\% \\end{algorithm}\nText\n"), [(0, 1, 3)]);
    }

    #[test]
    fn starts_a_line_of_its_own() {
        for doc in [
            "`\\begin{algorithm}`\n\\end{algorithm}\n",
            "\\begin{algorithms}\n\\STATE a\n\\end{algorithms}\n",
            "\\begin{equation}\nx\n\\end{equation}\n",
        ] {
            assert_eq!(found(doc), [], "{doc}");
        }
        for begin in ["\\begin{algorithm} [H]", "\\begin{algorithm} % one", "\\begin{algorithm}[1] \\STATE x"] {
            assert_eq!(found(&format!("Text\n{begin}\n\\end{{algorithm}}\n")), [(1, 2, 3)], "{begin}");
        }
    }

    #[test]
    fn the_fence_is_longer_than_any_in_the_text() {
        assert_eq!(found("\\begin{algorithm}\n```\n`````x\n\\end{algorithm}\n"), [(0, 3, 6)]);
        assert_eq!(found("\\begin{algorithm}\na `b` ``c``\n\\end{algorithm}\n"), [(0, 2, 3)]);
    }
}
