// What a parsed block is for collapsing, and the words that stand for it
// while it is collapsed: the chip of a table, figure, equation or code
// block, and the hint on a folded heading. No widgets: everything here reads
// the blocks the parser made.
#pragma once

#include "vn_core_bridge/lib.h"

#include <QString>

#include <span>
#include <vector>

namespace vn::folding {

enum class FoldKind {
    Table,
    Figure,   // An image on its own, or a diagram (Mermaid, Graphviz).
    Equation, // Display math.
    Code,     // Fenced or indented code (algorithms too), except diagrams.
    Heading,  // Folds the section under it; see Fold::level.
    Details,  // A foldable section of the document's own (see DetailsSection).
    Other,    // Not collapsible by itself.
};

struct Fold
{
    FoldKind kind = FoldKind::Other;
    int level = 0; // 1 to 6 for a Heading, else 0.
    bool operator==(const Fold &) const = default;
};

// (Never Details: a block alone does not tell; see detailsSections.)
Fold classify(const core::Block &block);

// A fenced `pseudocode`, `pseudo` or `algorithm` block: shown as the algorithm the
// core typeset into its HTML, or as its source when the HTML is empty (see
// core::pseudocode_error).
bool isPseudocode(const core::Block &block);

// The language of a diagram drawn from a code block, by its info string's
// first word (any case): "mermaid", or "dot" or "graphviz" (DOT).
enum class DiagramLanguage {
    None, // Not a diagram: shown as code.
    Mermaid,
    Graphviz,
};

DiagramLanguage diagramLanguage(QStringView lang);
// None for a block that is not code.
DiagramLanguage diagramLanguage(const core::Block &block);

// The chip of a collapsed block: label ("Table · 5 × 6", "Code · bash · 3
// lines", "Equation", "Figure", "Diagram", "Algorithm 2") and detail, the secondary text
// after it (a table's header cells, the first line of code, the TeX of an
// equation, the alt text of a picture). Both are one line; the detail is cut
// to a length that suits a chip (the view elides it further to the width it
// has). Empty for blocks that are not Table, Figure, Equation or Code.
//
// A table's size is columns × rows with the header row counted in the rows,
// as the design mockups show it (5 columns, a header and 5 rows: "5 × 6").
struct Chip
{
    QString label;
    QString detail;
};

Chip chipText(const core::Block &block);

// What the blocks of a folded section are, by kind in order of first
// appearance: "3 paragraphs", "1 list, 1 paragraph", "1 table, 2 paragraphs".
// Hidden blocks (link definitions) are not counted; empty if nothing is left.
QString sectionHint(std::span<const core::Block> hidden);

// The hint as it shows after a folded heading: "· 3 paragraphs hidden".
QString sectionHintLine(std::span<const core::Block> hidden);

// A foldable section written in the document: <details> with a <summary>.
// The block `first` has its summary, the block `last` its end tag (the same
// block for a section that is all in one).
struct DetailsSection
{
    int first = 0;
    int last = 0;
    bool open = false; // How it starts: the `open` attribute.
    bool operator==(const DetailsSection &) const = default;
};

// The sections of a document, by their first block. Tags without a partner
// (never closed, closed twice) make none: their blocks show as they are.
std::vector<DetailsSection> detailsSections(std::span<const core::Block> blocks);

// The first or last block of a section as it is shown: the summary, bold,
// with what follows it in the block if the section is open; of the last block
// what is before the end tag, or Hidden if that is nothing. `block` must be
// one of a section found by detailsSections().
core::Block detailsBlock(const core::Block &block, bool open);

// The user state (QTextBlock) of the summary's lines in that HTML.
inline constexpr int summaryState = 7;

// One past the last block of the section under the heading at `heading`:
// the blocks up to the next heading of the same or a higher level (a lower
// number), or the end. The section's blocks are [heading + 1, result), none
// when the next block is already such a heading. A block that is not a
// heading has no section: heading + 1. With the document's foldable sections
// (`details`), one after the heading counts as one block, whatever headings
// are in it, and a heading in one has a section no longer than that.
int sectionEnd(std::span<const core::Block> blocks, int heading, std::span<const DetailsSection> details = {});

} // namespace vn::folding
