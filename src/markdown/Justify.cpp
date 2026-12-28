#include "Justify.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace vn::justify {

namespace {

// What a line costs, in Knuth and Plass's demerits. A line whose spaces are
// `easyStretch` wider (as a part of a normal space) or `easyShrink` narrower
// has a badness of 100; a hyphen is worth a little less than that.
constexpr qreal easyStretch = 0.6;
constexpr qreal easyShrink = 0.25;
constexpr qreal hyphenDemerits = 2500;
constexpr qreal hyphenAfterHyphen = 6000;
constexpr qreal brokenAnywhere = 5000;
constexpr qreal shortDemerits = 100000; // At the least; more, the shorter.
constexpr qreal shortAndDivided = 400000; // A short line ending in a hyphen is worth much text.
constexpr qreal lonelyEnd = 4000; // A last line of a single piece.
// Rounding: Qt lays text out in 64ths of a pixel.
constexpr qreal slack = 0.01;
// A line without spaces is filled if it is this close to the edge.
constexpr qreal nearEdge = 0.5;

bool endsInHyphen(const Piece &piece)
{
    return piece.after == Piece::After::Hyphen || piece.dash;
}

class Breaker
{
public:
    Breaker(const std::vector<Piece> &pieces, qreal width, qreal space, Mode mode, const Limits &limits)
        : m_pieces(pieces)
        , m_width(width)
        , m_space(std::max(space, qreal(0.01)))
        , m_hangs(mode == Mode::Paragraph)
        , m_limits(limits)
        , m_letters(pieces.size() + 1)
        , m_fixed(pieces.size() + 1)
        , m_gaps(pieces.size() + 1)
    {
        for (size_t i = 0; i < pieces.size(); ++i) {
            const Piece &p = pieces[i];
            const bool grows = p.after == Piece::After::Space;
            m_letters[i + 1] = m_letters[i] + p.letters + (grows ? p.space : 0);
            m_fixed[i + 1] = m_fixed[i] + p.fixed + (p.after == Piece::After::FixedSpace ? p.space : 0);
            m_gaps[i + 1] = m_gaps[i] + p.gaps + (grows ? 1 : 0);
        }
    }

    int count() const { return int(m_pieces.size()); }

    enum class Fit { TooWide, Filled, Short };
    struct Set
    {
        Fit fit = Fit::TooWide;
        Line line;
        qreal demerits = 0;
    };

    // Pieces [i, j) as a line.
    Set set(int i, int j) const
    {
        const Piece &last = m_pieces[size_t(j - 1)];
        const bool space = last.after == Piece::After::Space;
        const qreal letters = m_letters[size_t(j)] - m_letters[size_t(i)] - (space ? last.space : 0)
                              + (last.after == Piece::After::Hyphen ? last.hyphen : 0);
        const qreal fixed = m_fixed[size_t(j)] - m_fixed[size_t(i)]
                            - (last.after == Piece::After::FixedSpace ? last.space : 0);
        const int gaps = m_gaps[size_t(j)] - m_gaps[size_t(i)] - (space ? 1 : 0);

        Set result;
        result.line = {i, j, 100, 0, false};
        const qreal natural = letters + fixed;
        if (j == count()) {
            // The last line, at its natural width.
            result.fit = natural <= m_width + slack ? Fit::Short : Fit::TooWide;
            result.demerits = i > 0 && j - i == 1 ? lonelyEnd : 0;
            return result;
        }
        const qreal width = m_width + (m_hangs ? last.hang : 0);
        // The letters take what they can, in whole per cents towards none
        // (the spaces then never make up for them), the spaces the rest.
        const qreal wanted = letters > 0 ? (width - natural) / letters * 100 : 0;
        const int stretch = int(std::clamp(gaps > 0 ? std::trunc(wanted) : std::round(wanted),
                                           qreal(-m_limits.letters), qreal(m_limits.letters)));
        const qreal rest = width - fixed - letters * (100 + stretch) / 100;
        const qreal gap = gaps > 0 ? rest / gaps : 0;
        const qreal ratio = (100 + stretch) / 100.0 + gap / m_space; // Of a space to a normal one.
        const bool wide = gaps > 0 ? ratio > m_limits.widest : rest > nearEdge;
        const bool narrow = gaps > 0 ? ratio < m_limits.narrowest : rest < -slack;
        if (narrow)
            return result; // (Too wide.)
        if (wide) {
            result.fit = Fit::Short;
            const qreal empty = (width - natural) / m_width;
            result.demerits = shortDemerits * (1 + 10 * empty) * (1 + 10 * empty);
        } else {
            result.fit = Fit::Filled;
            result.line.stretch = 100 + stretch;
            result.line.gap = gap;
            result.line.filled = true;
            const qreal off = ratio > 1 ? (ratio - 1) / easyStretch : (1 - ratio) / easyShrink;
            const qreal badness = 100 * off * off * off + std::abs(stretch);
            result.demerits = (1 + badness) * (1 + badness);
        }
        if (last.after == Piece::After::Hyphen)
            result.demerits += wide ? shortAndDivided : hyphenDemerits;
        else if (last.after == Piece::After::Anywhere)
            result.demerits += brokenAnywhere;
        return result;
    }

    // What the line adds to the score of those before it, `run` of which
    // (at most 2 are counted) end in a hyphen, one after the other; `run`
    // becomes that with this line.
    Score cost(const Set &set, int &run) const
    {
        Score score;
        const bool last = set.line.end == count();
        score.overfull = set.fit == Fit::TooWide;
        score.unfilled = set.fit == Fit::Short && !last;
        score.demerits = set.demerits;
        if (!last && endsInHyphen(m_pieces[size_t(set.line.end - 1)])) {
            score.hyphenRuns = run >= 2;
            if (run > 0)
                score.demerits += hyphenAfterHyphen;
            run = std::min(run + 1, 2);
        } else {
            run = 0;
        }
        return score;
    }

    std::vector<Line> lines() const
    {
        std::vector<Line> result;
        int run = 0;
        for (int i = 0; i < count();) {
            if (const Set rest = set(i, count()); rest.fit != Fit::TooWide) {
                result.push_back(rest.line);
                break;
            }
            // The best of what fills the line; else what fills it most.
            std::optional<Set> best;
            Score least;
            for (int j = i + 1; j < count(); ++j) {
                const Set line = set(i, j);
                if (line.fit == Fit::TooWide)
                    break;
                int after = run;
                const Score score = cost(line, after);
                if (!best || score < least) {
                    best = line;
                    least = score;
                }
            }
            if (!best) // A piece wider than the column.
                best = set(i, i + 1);
            cost(*best, run);
            result.push_back(best->line);
            i = best->line.end;
        }
        return result;
    }

    std::vector<Line> paragraph() const
    {
        // The least score of the lines up to each piece, for each number of
        // hyphens in a row they end in. Only the starts within a line's
        // width of a piece are tried, so the time grows with the text's
        // length (times that width).
        struct Node
        {
            bool reached = false;
            Score score;
            int from = 0;
            int fromRun = 0;
        };
        std::vector<std::array<Node, 3>> nodes(size_t(count()) + 1);
        nodes[0][0].reached = true;
        for (int j = 1; j <= count(); ++j) {
            for (int i = j - 1; i >= 0; --i) {
                const Set line = set(i, j);
                if (line.fit == Fit::TooWide && i < j - 1)
                    break;
                for (int run = 0; run < 3; ++run) {
                    const Node &before = nodes[size_t(i)][size_t(run)];
                    if (!before.reached)
                        continue;
                    int after = run;
                    Score score = cost(line, after);
                    score.overfull += before.score.overfull;
                    score.unfilled += before.score.unfilled;
                    score.hyphenRuns += before.score.hyphenRuns;
                    score.demerits += before.score.demerits;
                    Node &node = nodes[size_t(j)][size_t(after)];
                    if (!node.reached || score < node.score)
                        node = {true, score, i, run};
                }
                if (line.fit == Fit::TooWide)
                    break;
            }
        }
        int run = 0;
        for (int r = 1; r < 3; ++r) {
            const Node &node = nodes.back()[size_t(r)];
            if (node.reached && (!nodes.back()[size_t(run)].reached || node.score < nodes.back()[size_t(run)].score))
                run = r;
        }
        std::vector<Line> result;
        for (int j = count(); j > 0;) {
            const Node &node = nodes[size_t(j)][size_t(run)];
            result.push_back(set(node.from, j).line);
            j = node.from;
            run = node.fromRun;
        }
        std::reverse(result.begin(), result.end());
        return result;
    }

private:
    const std::vector<Piece> &m_pieces;
    qreal m_width;
    qreal m_space;
    bool m_hangs;
    Limits m_limits;
    // Sums over the pieces before each one, the spaces after them included.
    std::vector<qreal> m_letters;
    std::vector<qreal> m_fixed;
    std::vector<int> m_gaps;
};

} // namespace

std::vector<Line> breakLines(const std::vector<Piece> &pieces, qreal width, qreal space, Mode mode,
                             const Limits &limits)
{
    const Breaker breaker(pieces, width, space, mode, limits);
    return mode == Mode::Paragraph ? breaker.paragraph() : breaker.lines();
}

Score score(const std::vector<Piece> &pieces, const std::vector<Line> &lines, qreal width, qreal space, Mode mode,
            const Limits &limits)
{
    const Breaker breaker(pieces, width, space, mode, limits);
    Score total;
    int run = 0;
    for (const Line &line : lines) {
        const Score one = breaker.cost(breaker.set(line.first, line.end), run);
        total.overfull += one.overfull;
        total.unfilled += one.unfilled;
        total.hyphenRuns += one.hyphenRuns;
        total.demerits += one.demerits;
    }
    return total;
}

} // namespace vn::justify
