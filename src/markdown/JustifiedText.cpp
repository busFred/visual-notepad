#include "JustifiedText.h"

#include "vn_core_bridge/lib.h"

#include <QFontMetricsF>
#include <QGlyphRun>
#include <QHash>
#include <QTextBlock>
#include <QTextBoundaryFinder>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextLayout>

#include <algorithm>
#include <cmath>

namespace vn {

using justify::Piece;

namespace {

// What characters of a paragraph may be divided, stretched and spaced.
enum Kind : char { Prose, Fixed };

struct Paragraph
{
    QTextBlock block;
    QString text;
    std::vector<Kind> kinds; // Of each character.
    struct Font
    {
        int end = 0; // One past the last character of the fragment it is of.
        QTextCharFormat format;
        qreal hyphen = -1; // Their widths, once asked for.
        qreal space = -1;
    };
    std::vector<Font> fonts; // Ascending.
};

// Text that is the address it links to, or shows one.
bool isAddress(QStringView text, const QString &href)
{
    if (text.isEmpty() || std::any_of(text.begin(), text.end(), [](QChar c) { return c.isSpace(); }))
        return false;
    return text == href || text.contains(QLatin1String("://")) || text.startsWith(QLatin1String("www."))
           || (href.startsWith(QLatin1String("mailto:")) && text.contains(u'@'));
}

// Whether a paragraph laid out plainly is one to justify: body text set from
// left to right against the left margin, on more than one line, all as wide
// as each other (no picture floats beside it).
bool suits(const QTextBlock &block)
{
    const QTextBlockFormat format = block.blockFormat();
    const QTextLayout *layout = block.layout();
    if (!layout || layout->lineCount() < 2 || format.headingLevel() > 0 || format.nonBreakableLines()
        || format.textIndent() != 0 || (format.alignment() & (Qt::AlignRight | Qt::AlignHCenter | Qt::AlignJustify)))
        return false;
    const QTextLine first = layout->lineAt(0);
    for (int i = 1; i < layout->lineCount(); ++i) {
        const QTextLine line = layout->lineAt(i);
        if (line.width() != first.width() || line.x() != first.x())
            return false;
    }
    const QString text = block.text();
    return first.width() > 0 && std::none_of(text.begin(), text.end(), [](QChar c) {
        if (c == u'\t')
            return true;
        if (c.unicode() < 0x590)
            return false;
        const QChar::Direction direction = c.direction();
        return direction == QChar::DirR || direction == QChar::DirAL || direction == QChar::DirRLE
               || direction == QChar::DirRLO || direction == QChar::DirRLI;
    });
}

Paragraph read(const QTextBlock &block, const QString &codeFamily)
{
    Paragraph p{block, block.text(), {}, {}};
    p.kinds.assign(size_t(p.text.size()), Prose);
    const auto fix = [&](int from, int to) { std::fill(p.kinds.begin() + from, p.kinds.begin() + to, Fixed); };
    int linkFrom = 0; // Of the run of fragments with the address `link`.
    QString link;
    const auto endLink = [&](int to) {
        if (link.isEmpty())
            return;
        if (link.startsWith(QLatin1String("vn-task:"))) // A task's box, with the space after it.
            fix(linkFrom, qMin(to + 1, int(p.text.size())));
        else if (isAddress(QStringView(p.text).mid(linkFrom, to - linkFrom), link))
            fix(linkFrom, to);
    };
    for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        const QTextCharFormat format = fragment.charFormat();
        const int from = fragment.position() - block.position();
        const int to = from + fragment.length();
        if (const QString href = format.isAnchor() ? format.anchorHref() : QString(); href != link) {
            endLink(from);
            link = href;
            linkFrom = from;
        }
        const QStringList families = format.fontFamilies().toStringList();
        if (format.objectType() != QTextFormat::NoObject || format.isImageFormat()
            || (!families.isEmpty() && families.first() == codeFamily)
            || format.hasProperty(QTextFormat::FontWordSpacing) || format.hasProperty(QTextFormat::FontLetterSpacing)
            || format.hasProperty(QTextFormat::FontStretch))
            fix(from, to);
        p.fonts.push_back({to, format});
    }
    endLink(int(p.text.size()));
    return p;
}

// The font of a character of the paragraph.
Paragraph::Font &fontAt(Paragraph &paragraph, int position)
{
    return *std::upper_bound(paragraph.fonts.begin(), paragraph.fonts.end(), position,
                             [](int at, const Paragraph::Font &font) { return at < font.end; });
}

// Of a hyphen, or a space, in the font of a character.
qreal widthOf(QChar c, Paragraph &paragraph, int position)
{
    Paragraph::Font &font = fontAt(paragraph, position);
    qreal &width = c == u' ' ? font.space : font.hyphen;
    if (width < 0)
        width = QFontMetricsF(font.format.font()).horizontalAdvance(c);
    return width;
}

// How wide letters are set when asked for at `stretch` per cent: a font's
// size is rounded, which over a line is more than shows. Taken from some
// text, once for each font.
qreal setStretch(const QFont &font, int stretch)
{
    static QHash<QString, qreal> known;
    if (stretch == 100)
        return 1;
    const QString key = font.key() + u'|' + QString::number(stretch);
    if (const auto it = known.constFind(key); it != known.constEnd())
        return *it;
    if (known.size() > 500) // (Of a few sizes of a few fonts, by zooming.)
        known.clear();
    const QString text = QStringLiteral("those letters are more or less as common here as they are in English text");
    QFont stretched = font;
    stretched.setStretch(stretch);
    const qreal width = QFontMetricsF(font).horizontalAdvance(text);
    const qreal set = width > 0 ? QFontMetricsF(stretched).horizontalAdvance(text) / width : stretch / 100.0;
    known.insert(key, set);
    return set;
}

// Where each character is in the lines of a paragraph laid out plainly. A
// line's glyphs are asked for all at once: QTextLine::cursorToX walks the
// paragraph from its start for every character (time in the square of its
// length). It is asked only where the glyphs do not say (see readLine).
class Places
{
public:
    explicit Places(Paragraph &paragraph)
        : m_layout(paragraph.block.layout())
        , m_x(size_t(paragraph.text.size()))
        , m_lines(size_t(m_layout->lineCount()))
    {
        for (int i = 0; i < m_layout->lineCount(); ++i)
            m_lines[size_t(i)] = readLine(paragraph, m_layout->lineAt(i));
    }

    int lineCount() const { return int(m_lines.size()); }
    int lineEnd(int line) const { return m_lines[size_t(line)].end; }
    // The width of [from, to), all of it in `line`.
    qreal width(int line, int from, int to) const
    {
        const Line &l = m_lines[size_t(line)];
        if (!l.known) {
            const QTextLine at = m_layout->lineAt(line);
            return at.cursorToX(to) - at.cursorToX(from);
        }
        return (to < l.end ? m_x[size_t(to)] : l.right) - m_x[size_t(from)];
    }

private:
    struct Line
    {
        int end = 0;       // One past its last character.
        qreal right = 0;   // Where that one ends.
        bool known = true; // m_x has its characters.
    };

    // A line is not known if the glyphs do not go through its characters one
    // by one: ligatures, characters not shown, some in another font.
    Line readLine(Paragraph &paragraph, const QTextLine &line)
    {
        Line result{line.textStart() + line.textLength(), 0, false};
        int at = line.textStart();
        // Objects have no glyph.
        const auto passObjects = [&](int to) {
            for (; at < to && paragraph.text.at(at) == QChar::ObjectReplacementCharacter; ++at)
                m_x[size_t(at)] = line.cursorToX(at);
        };
        const QList<QGlyphRun> runs =
            line.glyphRuns(-1, -1, QTextLayout::RetrieveGlyphPositions | QTextLayout::RetrieveStringIndexes);
        for (const QGlyphRun &run : runs) {
            const QList<QPointF> positions = run.positions();
            const QList<qsizetype> indexes = run.stringIndexes();
            if (positions.size() != indexes.size() || indexes.isEmpty())
                return result;
            passObjects(int(qMin(indexes.first(), qsizetype(result.end))));
            for (qsizetype i = 0; i < indexes.size(); ++i, ++at) {
                if (at >= result.end || indexes.at(i) != at)
                    return result;
                m_x[size_t(at)] = positions.at(i).x();
            }
        }
        passObjects(result.end);
        // The spaces a line ends with have none either.
        result.right = line.x() + line.horizontalAdvance();
        for (; at < result.end; ++at) {
            if (!paragraph.text.at(at).isSpace())
                return result;
            m_x[size_t(at)] = result.right;
            if (paragraph.text.at(at) != QChar(QChar::LineSeparator))
                result.right += widthOf(u' ', paragraph, at);
        }
        result.known = true;
        return result;
    }

    const QTextLayout *m_layout;
    std::vector<qreal> m_x;
    std::vector<Line> m_lines;
};

// Widths in a paragraph laid out plainly; asked for from its start to its end.
class Ruler
{
public:
    explicit Ruler(const Places *places)
        : m_places(places)
    {
    }

    // Of the characters [from, to), which may go on over the lines' ends.
    qreal width(int from, int to)
    {
        qreal width = 0;
        while (from < to) {
            while (m_line + 1 < m_places->lineCount() && from >= m_places->lineEnd(m_line))
                ++m_line;
            const int end = m_line + 1 < m_places->lineCount() ? qMin(to, m_places->lineEnd(m_line)) : to;
            width += m_places->width(m_line, from, end);
            from = end;
        }
        return width;
    }

private:
    const Places *m_places;
    int m_line = 0;
};

// The pieces of the text [from, to) and where each starts and ends in it
// (the space after it left out).
struct Cut
{
    int from = 0;
    int to = 0;
};

class Cutter
{
public:
    Cutter(Paragraph &paragraph, justify::Mode mode)
        : m_p(paragraph)
        , m_mode(mode)
        , m_places(paragraph)
        , m_ruler(&m_places)
        , m_width(paragraph.block.layout()->lineAt(0).width())
        , m_finder(QTextBoundaryFinder::Line, paragraph.text)
        , m_hyphens(core::hyphen_points(rust::Slice<const uint16_t>(
              reinterpret_cast<const uint16_t *>(paragraph.text.utf16()), size_t(paragraph.text.size()))))
        , m_boundary(int(m_finder.toNextBoundary()))
    {
    }

    qreal width() const { return m_width; }
    // Of a normal space: the paragraph's own, not the one between a pair of
    // letters that stand closer (kerning).
    qreal space() const { return widthOf(u' ', m_p, firstProse()); }
    // How much wider the letters of a line get than it was reckoned with.
    qreal wider(const std::vector<Piece> &pieces, const justify::Line &line) const
    {
        if (line.stretch == 100)
            return 0;
        qreal letters = 0;
        for (int i = line.first; i < line.end; ++i) {
            const Piece &piece = pieces[size_t(i)];
            letters += piece.letters;
            if (piece.after == Piece::After::Space && i + 1 < line.end)
                letters += piece.space;
            else if (piece.after == Piece::After::Hyphen && i + 1 == line.end)
                letters += piece.hyphen;
        }
        return letters * (setStretch(formatAt(firstProse()).font(), line.stretch) - line.stretch / 100.0);
    }

    void cut(int from, int to, std::vector<Piece> &pieces, std::vector<Cut> &cuts)
    {
        int start = from;
        while (start < to) {
            // The next place where the line may end.
            Piece piece;
            int end = to;
            int next = to;
            for (;;) {
                while (m_boundary >= 0 && m_boundary <= start)
                    m_boundary = int(m_finder.toNextBoundary());
                while (m_hyphen < m_hyphens.size() && int(m_hyphens[m_hyphen]) <= start)
                    ++m_hyphen;
                const int boundary = m_boundary >= 0 ? qMin(m_boundary, to) : to;
                const int hyphen = m_hyphen < m_hyphens.size() ? int(m_hyphens[m_hyphen]) : to;
                next = qMin(boundary, hyphen);
                if (next >= to) {
                    end = next = to;
                    piece.after = Piece::After::Plain;
                    break;
                }
                const QChar last = m_p.text.at(next - 1);
                const bool fixed = m_p.kinds[size_t(next - 1)] == Fixed;
                const bool inside = fixed && m_p.kinds[size_t(next)] == Fixed && !last.isSpace()
                                    && last != QChar::ObjectReplacementCharacter
                                    && m_p.text.at(next) != QChar::ObjectReplacementCharacter;
                if (next == hyphen && next != boundary) {
                    ++m_hyphen;
                    if (!fixed && m_p.kinds[size_t(next)] == Prose) {
                        end = next;
                        piece.after = Piece::After::Hyphen;
                        break;
                    }
                    continue;
                }
                m_boundary = int(m_finder.toNextBoundary());
                if (inside)
                    continue;
                if (last.isSpace()) {
                    if (next - 1 == start) // (Spaces in a row: at the line's end or start, no break of their own.)
                        continue;
                    end = next - 1;
                    piece.after = fixed ? Piece::After::FixedSpace : Piece::After::Space;
                } else {
                    end = next;
                    piece.after = last == QChar(QChar::SoftHyphen) ? Piece::After::Hyphen : Piece::After::Plain;
                }
                break;
            }
            const Ruler here = m_ruler;
            measure(start, end, piece, m_ruler);
            if (piece.after == Piece::After::Space || piece.after == Piece::After::FixedSpace) {
                piece.space = m_ruler.width(end, next);
            } else if (piece.after == Piece::After::Hyphen) {
                piece.hyphen = widthOf(u'-', m_p, end - 1);
            }
            hang(end, piece);
            if (piece.letters + piece.fixed > m_width)
                cutAnywhere(start, end, piece, here, pieces, cuts);
            else
                add(piece, {start, end}, pieces, cuts);
            start = next;
        }
    }

    // A space that grows with its line (in prose).
    bool isGap(int position) const
    {
        const QChar c = m_p.text.at(position);
        return c == u' ' || c == QChar(QChar::Nbsp);
    }

    const QTextCharFormat &formatAt(int position) const { return fontAt(m_p, position).format; }

private:
    int firstProse() const
    {
        const auto prose = std::find(m_p.kinds.begin(), m_p.kinds.end(), Prose);
        return prose == m_p.kinds.end() ? 0 : int(prose - m_p.kinds.begin());
    }

    void add(const Piece &piece, const Cut &cut, std::vector<Piece> &pieces, std::vector<Cut> &cuts)
    {
        pieces.push_back(piece);
        cuts.push_back(cut);
    }

    void measure(int from, int to, Piece &piece, Ruler &ruler)
    {
        while (from < to) {
            const Kind kind = m_p.kinds[size_t(from)];
            int end = from;
            while (end < to && m_p.kinds[size_t(end)] == kind) {
                // (Qt spaces a run of spaces once.)
                if (kind == Prose && isGap(end) && (end + 1 >= to || !isGap(end + 1)))
                    ++piece.gaps;
                ++end;
            }
            (kind == Prose ? piece.letters : piece.fixed) += ruler.width(from, end);
            from = end;
        }
    }

    // Hyphens, commas and full stops stand half their width past the edge.
    void hang(int end, Piece &piece)
    {
        const QChar last = m_p.text.at(end - 1);
        piece.dash = last == u'-' || last == QChar(0x2010);
        if (m_mode != justify::Mode::Paragraph || m_p.kinds[size_t(end - 1)] == Fixed)
            return;
        if (piece.after == Piece::After::Hyphen)
            piece.hang = piece.hyphen / 2;
        else if (piece.dash || last == u',' || last == u'.')
            piece.hang = QFontMetricsF(formatAt(end - 1).font()).horizontalAdvance(last) / 2;
    }

    // A word (or address, or code) longer than a line has to be divided:
    // where the text may be broken (after a slash); what is still longer
    // than a line between two such places, anywhere, as Qt does.
    void cutAnywhere(int from, int to, const Piece &whole, Ruler ruler, std::vector<Piece> &pieces,
                     std::vector<Cut> &cuts)
    {
        const QString word = m_p.text.mid(from, to - from);
        const auto part = [&](int start, int end, Piece::After after) {
            Piece piece;
            piece.after = after;
            if (end == word.size()) {
                piece = whole;
                piece.letters = piece.fixed = 0;
                piece.gaps = 0;
            }
            measure(from + start, from + end, piece, ruler);
            return piece;
        };
        QTextBoundaryFinder breaks(QTextBoundaryFinder::Line, word);
        int start = 0;
        for (int end = int(breaks.toNextBoundary()); end > 0; end = int(breaks.toNextBoundary())) {
            const Ruler here = ruler;
            const Piece piece = part(start, end, Piece::After::Plain);
            if (piece.letters + piece.fixed <= m_width) {
                add(piece, {from + start, from + end}, pieces, cuts);
            } else {
                ruler = here;
                QTextBoundaryFinder graphemes(QTextBoundaryFinder::Grapheme, word);
                graphemes.setPosition(start);
                for (int at = start; at < end;) {
                    const int next = qMin(int(graphemes.toNextBoundary()), end);
                    add(part(at, next, next < end ? Piece::After::Anywhere : Piece::After::Plain),
                        {from + at, from + next}, pieces, cuts);
                    at = next;
                }
            }
            start = end;
        }
    }

    Paragraph &m_p;
    justify::Mode m_mode;
    Places m_places;
    Ruler m_ruler;
    qreal m_width;
    QTextBoundaryFinder m_finder;
    rust::Vec<uint32_t> m_hyphens;
    size_t m_hyphen = 0;
    int m_boundary;
};

// A paragraph's formats: which of them are of a line, and where that is to end.
struct SetLine
{
    int end = 0; // In the document's paragraph.
    qreal width = 0;
    int gaps = 0;
    qreal gap = 0;
    qsizetype firstFormat = 0;
    qsizetype lastFormat = 0; // (One past it.)
};

struct SetParagraph
{
    QTextBlock block;
    QList<QTextLayout::FormatRange> formats;
    std::vector<SetLine> lines;
};

QTextCharFormat lineFormat(int stretch, qreal gap)
{
    QTextCharFormat format;
    if (stretch != 100)
        format.setFontStretch(stretch);
    if (gap != 0)
        format.setFontWordSpacing(gap);
    return format;
}

// Whether Qt may break the paragraph's lines by itself, or only at its line
// separators: a line set to end at the edge, or a little past it, it would
// break before the last word.
void setBreakable(const QTextBlock &block, bool on)
{
    QTextCursor cursor(block);
    QTextBlockFormat format = block.blockFormat();
    if (on)
        format.clearProperty(QTextFormat::BlockNonBreakableLines);
    else
        format.setNonBreakableLines(true);
    cursor.setBlockFormat(format);
}

// (Qt lays out in 64ths of a pixel: no more formats than differ in them.)
qreal rounded(qreal gap)
{
    return std::round(gap * 64) / 64;
}

// Qt may set the letters a little wider or narrower than reckoned with (each
// glyph's width is rounded; a font may not take a width at all): where a line
// misses its end by more than shows, its spaces make up for it. That lays the
// paragraph out once more; few need it.
void settle(std::vector<SetParagraph> &set, QTextDocument &doc)
{
    constexpr qreal shows = 0.25;
    doc.size();
    std::vector<SetParagraph *> off;
    for (SetParagraph &paragraph : set) {
        const QTextLayout *layout = paragraph.block.layout();
        bool misses = false;
        for (const SetLine &one : paragraph.lines) {
            const QTextLine line = layout->lineForTextPosition(one.end - 1);
            if (one.gaps == 0 || !line.isValid())
                continue;
            const qreal rest = one.width - (line.cursorToX(one.end) - line.x());
            if (qAbs(rest) <= shows)
                continue;
            misses = true;
            const qreal gap = rounded(one.gap + rest / one.gaps);
            for (qsizetype i = one.firstFormat; i < one.lastFormat; ++i)
                paragraph.formats[i].format.setFontWordSpacing(gap);
        }
        if (misses)
            off.push_back(&paragraph);
    }
    if (off.empty())
        return;
    QTextCursor cursor(&doc);
    cursor.beginEditBlock();
    for (const SetParagraph *paragraph : off)
        paragraph->block.layout()->setFormats(paragraph->formats);
    cursor.endEditBlock();
}

} // namespace

void JustifiedText::layOut(QTextDocument &doc, qreal width, justify::Mode mode, const QString &codeFamily)
{
    undo(doc);
    if (mode != justify::Mode::Off) {
        // Qt keeps the glyphs it laid out, whose widths are asked for next.
        for (QTextBlock block = doc.begin(); block.isValid(); block = block.next())
            block.layout()->setCacheEnabled(true);
    }
    doc.setTextWidth(width);
    if (mode == justify::Mode::Off)
        return;
    doc.size(); // (Qt lays the end of a long document out later otherwise.)

    std::vector<SetParagraph> set;
    std::vector<QTextCharFormat> hyphens; // Of the breaks with one, in order.
    int added = 0;
    std::vector<Piece> pieces;
    std::vector<Cut> cuts;
    // (Tables are frames of their own: left out.)
    for (auto it = doc.rootFrame()->begin(); !it.atEnd(); ++it) {
        const QTextBlock block = it.currentBlock();
        if (!block.isValid() || !suits(block))
            continue;
        Paragraph paragraph = read(block, codeFamily);
        Cutter cutter(paragraph, mode);
        const size_t breaksBefore = m_breaks.size();
        SetParagraph result{block, {}, {}};
        const int start = block.position();
        const int length = int(paragraph.text.size());
        int inBlock = 0; // Characters put into this paragraph so far.
        // The text up to each line break of its own is set for itself: the
        // line that ends in one keeps its width, as the last one does.
        for (int from = 0; from <= length;) {
            int to = int(paragraph.text.indexOf(QChar(QChar::LineSeparator), from));
            if (to < 0)
                to = length;
            pieces.clear();
            cuts.clear();
            cutter.cut(from, to, pieces, cuts);
            const std::vector<justify::Line> lines = breakLines(pieces, cutter.width(), cutter.space(), mode);
            for (size_t i = 0; i < lines.size(); ++i) {
                const justify::Line &line = lines[i];
                const Piece &last = pieces[size_t(line.end - 1)];
                const int lineFrom = cuts[size_t(line.first)].from;
                const int lineTo = cuts[size_t(line.end - 1)].to;
                const bool broken = i + 1 < lines.size();
                const bool hyphen = broken && last.after == Piece::After::Hyphen;
                if (line.filled) {
                    SetLine one;
                    one.end = inBlock + lineTo + (hyphen ? 1 : 0);
                    one.width = cutter.width() + last.hang;
                    one.firstFormat = result.formats.size();
                    for (int at = lineFrom; at < lineTo;) {
                        int end = at;
                        while (end < lineTo && paragraph.kinds[size_t(end)] == paragraph.kinds[size_t(at)]) {
                            if (paragraph.kinds[size_t(end)] == Prose && cutter.isGap(end)
                                && (end + 1 >= lineTo || !cutter.isGap(end + 1)))
                                ++one.gaps;
                            ++end;
                        }
                        if (paragraph.kinds[size_t(at)] == Prose)
                            result.formats.append({inBlock + at, end - at + (hyphen && end == lineTo ? 1 : 0), {}});
                        at = end;
                    }
                    one.lastFormat = result.formats.size();
                    one.gap = one.gaps > 0 ? rounded(line.gap - cutter.wider(pieces, line) / one.gaps) : 0;
                    // (An empty format is kept, for settle() to fill.)
                    const QTextCharFormat format = lineFormat(line.stretch, one.gap);
                    for (qsizetype f = one.firstFormat; f < one.lastFormat; ++f)
                        result.formats[f].format = format;
                    result.lines.push_back(one);
                }
                if (!broken)
                    continue;
                Break b;
                b.at = start + lineTo;
                b.before = added;
                if (last.after == Piece::After::Space || last.after == Piece::After::FixedSpace) {
                    b.was = paragraph.text.at(lineTo);
                } else {
                    b.length = hyphen ? 2 : 1;
                    QTextCharFormat format = cutter.formatAt(lineTo - 1);
                    format.clearProperty(QTextFormat::AnchorName); // (An anchor is in one place.)
                    hyphens.push_back(format);
                }
                added += b.length;
                inBlock += b.length;
                m_breaks.push_back(b);
            }
            from = to + 1;
        }
        if (m_breaks.size() > breaksBefore) {
            m_paragraphs.push_back(block.blockNumber());
            set.push_back(std::move(result));
        }
    }
    if (m_breaks.empty())
        return;

    const bool undo = doc.isUndoRedoEnabled();
    doc.setUndoRedoEnabled(false);
    QTextCursor cursor(&doc);
    cursor.beginEditBlock();
    // From the end, so that the places before stay as they are in the text.
    for (auto b = m_breaks.rbegin(); b != m_breaks.rend(); ++b) {
        cursor.setPosition(b->at);
        if (b->length > 0) {
            cursor.insertText(b->length > 1 ? QStringLiteral("-\u2028") : QStringLiteral("\u2028"), hyphens.back());
            hyphens.pop_back();
        } else {
            cursor.setPosition(b->at + 1, QTextCursor::KeepAnchor);
            const QTextCharFormat format = cursor.charFormat();
            cursor.insertText(QStringLiteral("\u2028"), format);
        }
    }
    for (const SetParagraph &paragraph : set) {
        paragraph.block.layout()->setFormats(paragraph.formats);
        setBreakable(paragraph.block, false);
    }
    cursor.endEditBlock();
    doc.setUndoRedoEnabled(undo);
    settle(set, doc);
}

void JustifiedText::undo(QTextDocument &doc)
{
    if (m_breaks.empty())
        return;
    const bool undo = doc.isUndoRedoEnabled();
    doc.setUndoRedoEnabled(false);
    QTextCursor cursor(&doc);
    cursor.beginEditBlock();
    for (const int number : m_paragraphs) {
        const QTextBlock block = doc.findBlockByNumber(number);
        block.layout()->clearFormats();
        setBreakable(block, true);
    }
    for (auto b = m_breaks.rbegin(); b != m_breaks.rend(); ++b) {
        const int at = b->at + b->before;
        cursor.setPosition(at);
        cursor.setPosition(at + qMax(1, b->length), QTextCursor::KeepAnchor);
        if (b->length > 0) {
            cursor.removeSelectedText();
        } else {
            const QTextCharFormat format = cursor.charFormat();
            cursor.insertText(QString(b->was), format);
        }
    }
    cursor.endEditBlock();
    doc.setUndoRedoEnabled(undo);
    m_breaks.clear();
    m_paragraphs.clear();
}

// The characters put in before `position` of the text, those of a break
// there counted if `past` it.
int JustifiedText::added(int position, bool past) const
{
    const auto after = std::partition_point(m_breaks.begin(), m_breaks.end(), [&](const Break &b) {
        return past ? b.at <= position : b.at < position;
    });
    return after == m_breaks.begin() ? 0 : std::prev(after)->before + std::prev(after)->length;
}

int JustifiedText::toText(int position) const
{
    const auto after = std::partition_point(m_breaks.begin(), m_breaks.end(),
                                            [&](const Break &b) { return b.at + b.before < position; });
    if (after == m_breaks.begin())
        return position;
    const Break &b = *std::prev(after);
    return position - b.before - qMin(b.length, position - b.at - b.before);
}

QString JustifiedText::textOf(const QString &plain) const
{
    if (m_breaks.empty())
        return plain;
    QString text;
    text.reserve(plain.size());
    qsizetype from = 0;
    for (const Break &b : m_breaks) {
        const qsizetype at = b.at + b.before;
        text += QStringView(plain).sliced(from, at - from);
        // (As toPlainText() has a space that is not to be broken at: a plain one.)
        if (b.length == 0)
            text += b.was;
        from = at + qMax(1, b.length);
    }
    text += QStringView(plain).sliced(from);
    return text;
}

} // namespace vn
