// Breaking a paragraph into lines that all reach the right edge: which
// breaks to take, how much wider or narrower the letters of a line are set
// and what is left for its spaces. Widths only: no text, no fonts, no Qt
// layout (JustifiedText measures the text and sets it).
#pragma once

#include <QtTypes>

#include <vector>

namespace vn::justify {

enum class Mode {
    Off,
    // Each line is filled in turn, looking no further than what still fits
    // in it: the lines above an edit stay as they are.
    Lines,
    // The whole paragraph is weighed at once (Knuth and Plass's total fit),
    // and hyphens, commas and full stops stand slightly past the edge.
    Paragraph,
};

// Text between two places where a line may end, and what is there.
struct Piece
{
    enum class After {
        Space,      // A space, which a break takes the place of.
        FixedSpace, // The same, but it keeps its width (in inline code).
        Hyphen,     // Inside a word: broken there, the line gets a hyphen.
        Plain,      // Nothing between (after a dash or a hyphen of the text's own).
        Anywhere,   // Inside a word longer than a line, which has no better place.
    };
    qreal letters = 0; // Width of what may be set wider or narrower (its spaces included).
    qreal fixed = 0;   // Width of what may not (code, addresses, formulas, pictures).
    int gaps = 0;      // The spaces inside it that may grow (not at its ends).
    After after = After::Space;
    qreal space = 0;   // Width of the space after it (Space and FixedSpace).
    qreal hyphen = 0;  // Width of the hyphen a break adds (Hyphen).
    qreal hang = 0;    // How far a line that ends here may stand past the edge (Mode::Paragraph).
    bool dash = false; // It ends in a hyphen of its own (counts in a run of them).
};

struct Limits
{
    // Letters are set at most this much wider or narrower, in per cent.
    int letters = 2;
    // A space is at least and at most this many times as wide as a normal one.
    qreal narrowest = 0.8;
    qreal widest = 2;
};

struct Line
{
    int first = 0;     // Its pieces: [first, end).
    int end = 0;
    int stretch = 100; // Its letters' width, in per cent.
    qreal gap = 0;     // Added to each of its spaces that may grow.
    bool filled = false; // It reaches the edge (the last line, and one that cannot, do not).
    bool operator==(const Line &) const = default;
};

// The lines for a column `width` wide. `space` is the width of a normal
// space (of the narrowest in the paragraph, if they differ). The last line
// keeps its natural width, as does a line that cannot be filled within the
// limits: it ends short.
std::vector<Line> breakLines(const std::vector<Piece> &pieces, qreal width, qreal space, Mode mode,
                             const Limits &limits = {});

// How bad lines are, worst part first (compared in that order).
struct Score
{
    int overfull = 0;   // Lines wider than the column.
    int unfilled = 0;   // Lines but the last that end short.
    int hyphenRuns = 0; // Lines that end in a hyphen after two that do.
    qreal demerits = 0; // Wide and narrow spaces, hyphens.
    auto operator<=>(const Score &) const = default;
};
// Of lines breakLines() may make of the pieces (Mode::Paragraph makes the
// least there is).
Score score(const std::vector<Piece> &pieces, const std::vector<Line> &lines, qreal width, qreal space, Mode mode,
            const Limits &limits = {});

} // namespace vn::justify
