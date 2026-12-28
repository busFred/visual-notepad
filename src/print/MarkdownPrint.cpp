#include "print/MarkdownPrint.h"

#include "PlainText.h"
#include "Settings.h"
#include "Theme.h"
#include "markdown/BlockRenderer.h"
#include "markdown/BlockSpacing.h"
#include "markdown/Folding.h"
#include "markdown/MarkdownModel.h"
#include "markdown/PictureLayout.h"
#include "markdown/RemoteImages.h"
#include "markdown/VisualView.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QPainter>
#include <QHash>
#include <QLocale>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTextDocumentFragment>
#include <QUrl>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace vn::print {

namespace {

// The rendering's units: 96 a inch, as the screen's pixels the renderer's
// sizes (paddings, rules, the space between blocks) are made for.
constexpr qreal unitsPerInch = 96;
// Pictures and diagrams are kept at this many pixels a unit: 384 an inch.
constexpr qreal pictureRatio = 4;

// Fitting pages like LaTeX (Options::fitPages): the space between two blocks
// (spacing::betweenBlocks, on its gap row: Row::spacing) is glue, as TeX's,
// a share of its height that it may grow or give up.
// The shares are those of LaTeX's own skips (article class), whatever their
// size, so that they scale with ours:
// - Between blocks, \medskip: 6pt plus 2pt minus 2pt (\smallskip and
//   \bigskip have the same shares). Our space is about as high (0.6 of a
//   body line; \medskip is half of LaTeX's 12pt line at 10pt). LaTeX's
//   \parskip (0pt plus 1pt) has no height to shrink; \medskip is what TeX
//   would tighten between paragraphs. A third either way.
// - Before a heading, \section's 3.5ex plus 1ex minus .2ex: a heading
//   keeps its distance from what is before it; it grows by 2/7 and gives
//   up 2/35 (less than a unit at most sizes, so nothing).
// - After a heading, 2.3ex plus .2ex: it stays with what it heads, growing
//   by 2/23 and never shrinking.
// A gap between a heading and a heading is one before a heading.
constexpr qreal blockStretch = 1.0 / 3, blockShrink = 1.0 / 3;
constexpr qreal beforeHeadingStretch = 1.0 / 3.5, beforeHeadingShrink = 0.2 / 3.5;
constexpr qreal afterHeadingStretch = 0.2 / 2.3, afterHeadingShrink = 0;

// As VisualView's proportionBase: the height Qt takes a proportional line
// height of.
qreal proportionBase(const QFont &font)
{
    const QFontMetricsF metrics(font);
    return qCeil(metrics.ascent() + metrics.descent() + metrics.leading());
}

QFont pixelFont(QFont font, qreal pixels)
{
    font.setPixelSize(qMax(1, qRound(pixels)));
    // Advances as the font has them, not fitted to one resolution's pixels.
    font.setHintingPreference(QFont::PreferNoHinting);
    return font;
}

} // namespace

// What a row or a note keeps of its rendered blocks: its place among the
// blocks that may be let go (list(), with how many it holds then), and the
// bytes of their decoded pictures as when last used and its place among
// those holding some (touchPictures()).
struct MarkdownSource::Kept
{
    mutable bool listed = false;
    mutable std::list<int>::iterator listedAt;
    mutable int weight = 0;
    mutable qsizetype heldBytes = 0;
    mutable bool holding = false;
    mutable std::list<int>::iterator holdingAt;
};

// A row: a block, or a blank line between blocks (block.kind Hidden and
// gap set), at the width of a column. As in the Visual view, blank lines add
// no space of their own: the space between two blocks is on one gap row
// between them (spacing set), the first blank line's or, with none, a row of
// no line of its own; the other gap rows are 0 high.
struct MarkdownSource::Row : Kept
{
    int firstLine = 0;
    int lastLine = 0;
    bool gap = false;
    bool spacing = false; // A gap row with the space between two blocks
    core::Block block;
    int blockIndex = 0; // Among those parsed
    // Its block as rendered (block() makes it again if it was let go).
    mutable std::shared_ptr<RenderedBlock> rendered;
    bool made = false; // Rendered (its block may have been let go since)
    // The context it was rendered in, to make it again the same (a figure:
    // its own; the rest of a paragraph begun beside a figure: from
    // tailFrom, see RenderedBlock::createFrom); null: it is never let go
    // (a block that could come out otherwise if made again: see
    // remakeable()). Its caption and the text beside it go with it.
    std::shared_ptr<const RenderContext> madeIn;
    int tailFrom = 0;
    md::RowKind kind = md::RowKind::Normal;
    qreal scale = 1; // A table wider than the column is drawn smaller.
    int height = 0;
    QList<int> tops;
    QList<int> cuts;
    QStringList added; // Addresses of links, added after their text (withLinkAddresses)
    int headerTop = 0;
    int headerHeight = 0;
    bool pending = false;
    bool stale = true;      // To be rendered (again) when the layout reaches it
    bool figures = false;   // May have a picture or diagram: fits the column's height
    bool addresses = false; // Has a link withLinkAddresses() adds an address to
    bool tasks = false;     // Has task list boxes
    bool topHeading = false; // A heading of level 1
    bool heading = false;    // A heading of any level
    bool summary = false;    // The summary of a foldable section, with nothing after it
    // A gap row: between what and what (its glue, Options::fitPages), the
    // blocks either side of the gap rows it is one of.
    bool beforeHeading = false;
    bool afterHeading = false;
    bool rule = false;       // A thematic break
    int equation = 0;        // A display equation: its number (from 1)

    // Figures and tables.
    int item = -1;           // Index in m_items
    ItemAlign align = ItemAlign::Left;
    int fullHeight = 0;      // As laid out (a row on pages of its own is 0 high in the text)
    QList<int> pieceCuts;    // Its cuts there
    qreal x = 0;             // Where the block's left edge is in the column (units; < 0: in the margin)
    qreal paintWidth = 0;    // The width it is painted for (0: the column's)
    mutable std::shared_ptr<RenderedBlock> caption; // Under a figure, over a table
    QString captionHtml; // A table's, to make it again with its block
    qreal captionWidth = 0;
    std::shared_ptr<const RenderContext> captionIn;
    qreal captionX = 0;
    int captionTop = 0;      // In the row
    int blockTop = 0;        // Where the block starts in the row (under a table's caption)
    int figureBottom = 0;    // A figure's bottom in the row (the caption under it)
    qreal figureLeft = 0;    // Its left in the column, and width (units)
    qreal figureWidth = 0;
    md::Place place = md::Place::InText;
    bool floats = false;     // Moves on, the text after it filling the room
    bool shrinks = false;    // May be drawn smaller to stay
    bool detached = false;   // On pages of its own (ItemChoices: own page, sideways)
    bool sideways = false;
    qreal detachedScale = 1;
    std::vector<std::pair<int, int>> slices; // A split table's columns on each page: [from, to) after the first
    // Text beside a wrapped figure: rows of it (or the start of one), their
    // tops in this row; and of a row of that text, the figure's row.
    struct Beside
    {
        int row = 0;
        mutable std::shared_ptr<RenderedBlock> block; // Null for a blank line
        int top = 0;
        int height = 0;
    };
    std::vector<Beside> beside;
    // The context the text beside it was rendered in; null: it is never
    // let go.
    std::shared_ptr<const RenderContext> besideIn;
    qreal besideX = 0;
    int wrapOwner = -1;
    bool tail = false;       // The rest of a paragraph begun beside a figure
    // Footnotes.
    bool noteDefinition = false; // At the foot of columns instead
    QStringList refNames;        // The notes it refers to, in order
    QList<std::pair<int, int>> refs; // (y, note) of the notes first referred to here
    // Link addresses as footnotes: the names of its links' notes.
    QStringList linkNotes;
    bool synthetic = false;      // A link's footnote added at the end
    // "(Figure 2)" after its text: the item moved away (mentions).
    QStringList mention;
    bool mentionable = false;    // A paragraph, list or quote
    // Pictures side by side (Group::sideBySide): the row of the first of
    // them is all of them (`rendered` their pictures, `caption` the group's
    // own), the others' rows are nothing (joinedTo: that row).
    int group = -1;
    int joinedTo = -1;
    int blockOffset = 0; // Where its picture is in its block (one of several)
    struct Cell
    {
        int item = 0;
        QRectF picture; // In the group (units)
        QRectF room;    // Of its text
        QString html;
        mutable std::shared_ptr<RenderedBlock> text; // As a caption (made in captionIn)
        int row = 0;    // Which of the group's rows it is in, and its letter there
        QString letter;
    };
    std::vector<Cell> cells;
    std::vector<std::pair<int, int>> bands; // Its rows: from, to
};

struct MarkdownSource::GroupLayout
{
    qreal width = 0; // Of the group, and where it starts in the column (units)
    qreal x = 0;
    ItemAlign align = ItemAlign::Left;
    core::Block block; // Its pictures in the order they print
    together::Layout places;
    std::vector<Row::Cell> cells;
    QString captionHtml;
    std::shared_ptr<RenderedBlock> caption;
};

struct MarkdownSource::Note : Kept
{
    QString name;
    int row = -1; // Its definition (-1: a link's address, in html)
    int firstRow = -1; // The first row that refers to it
    QString html;
    mutable std::shared_ptr<RenderedBlock> rendered; // (As a row's: noteBlock().)
    std::shared_ptr<const RenderContext> madeIn;
    bool stale = true;
    bool pending = false; // Waits for a formula, diagram or picture, as a row
    int height = 0;
    QList<int> tops;
};

// A part of a row on a page of its own.
struct MarkdownSource::Piece
{
    int row = 0;
    int yFrom = 0;
    int yTo = 0;
    bool header = false; // The table's header row over it again
    int slice = -1;      // Of a split table: its columns (Row::slices)
    qreal x = 0;         // Where in the content area (units)
    qreal y = 0;
};

struct MarkdownSource::Page
{
    std::vector<md::Column> columns;
    bool sideways = false;
    std::vector<Piece> pieces; // A page of its own
    // On a page of its own, the footnotes first referred to there, at its
    // foot from notesTop (under a rule): parts of them (row: the note), the
    // rest of one that did not fit on the pages after it, which hold only
    // footnotes.
    std::vector<md::Segment> notes;
    int notesTop = 0;
    // The room the rule over them takes: less than noteRule() on a page
    // with little room left (see addDetachedPages).
    int noteRule = 0;
};

// The rows as md::ReadFlow reads them (see VisualView's ReadRows: the same
// kinds and breaks).
class MarkdownSource::Rows : public md::RowSource
{
public:
    explicit Rows(MarkdownSource *source)
        : m_source(source)
    {
    }

    int count() override { return int(m_source->m_rows.size()); }
    int height(int row) override { return rendered(row).height; }
    int firstLine(int row) override { return at(row).firstLine; }
    int lastLine(int row) override { return at(row).lastLine; }
    int rowForLine(int line) override
    {
        const auto &map = m_source->m_lineToRow;
        return map.empty() ? 0 : map[size_t(qBound(0, line, int(map.size()) - 1))];
    }
    md::RowKind kind(int row) override { return rendered(row).kind; }
    QList<int> cuts(int row) override { return rendered(row).cuts; }
    QList<int> lineTops(int row) override { return rendered(row).tops; }
    int headerHeight(int row) override { return rendered(row).headerHeight; }
    int minPieceLines(int row) override
    {
        const Row &r = rendered(row);
        return r.kind == md::RowKind::Table || r.group >= 0 || !m_source->m_options.avoidSingleLines ? 1 : 2;
    }
    bool breaksPageBefore(int row) override
    {
        const Row &r = at(row);
        const Options &options = m_source->m_options;
        return (options.breakBeforeTopHeading && r.topHeading) || (options.breakAtRules && r.rule);
    }
    md::Glue gapGlue(int row) override
    {
        const Row &r = at(row);
        if (!m_source->m_options.fitPages || !r.gap || !r.spacing || r.height <= 0)
            return {};
        const auto [stretch, shrink] = r.beforeHeading  ? std::pair(beforeHeadingStretch, beforeHeadingShrink)
                                       : r.afterHeading ? std::pair(afterHeadingStretch, afterHeadingShrink)
                                                        : std::pair(blockStretch, blockShrink);
        // (Down to whole units: never past the limits.)
        return {qFloor(r.height * stretch), qFloor(r.height * shrink)};
    }
    bool movesPictures(int row) override { return rendered(row).floats; }
    bool groupsPictures() override { return false; }
    md::Place place(int row) override { return rendered(row).place; }
    int shrunkHeight(int row, int room) override
    {
        const Row &r = rendered(row);
        if (!r.shrinks || r.figureBottom <= 0)
            return 0;
        // The figure smaller, its caption as it is.
        const int caption = r.height - r.figureBottom;
        return room >= caption + qCeil(r.figureBottom * leastShrink) ? qMin(room, r.height) : 0;
    }
    QList<int> footnotesIn(int row, int yFrom, int yTo) override
    {
        QList<int> notes;
        // (A row on pages of its own has its notes there: addDetachedPages.)
        if (!m_source->m_options.footnotesAtPageBottom || rendered(row).detached)
            return notes;
        for (const auto &[y, note] : rendered(row).refs) {
            if (y >= yFrom && y < yTo)
                notes.append(note);
        }
        std::sort(notes.begin(), notes.end());
        return notes;
    }
    int footnoteHeight(int note) override { return m_source->note(note).height; }
    QList<int> footnoteTops(int note) override { return m_source->note(note).tops; }
    int footnoteRule() override { return m_source->noteRule(); }
    bool footnotePlaced(int note) override
    {
        const auto &placed = m_source->m_notesPlaced;
        return note >= 0 && size_t(note) < placed.size() && placed[size_t(note)];
    }

    // The top of the visual line that has the start of a source line, by the
    // block's line anchors.
    int yOfLine(int row, int line) override
    {
        const Row &r = at(row);
        if (!r.made || line <= r.firstLine || r.group >= 0)
            return 0;
        qreal y = 0;
        const std::shared_ptr<const RenderedBlock> b = m_source->block(r);
        for (const auto &[offset, top] : b->lineAnchors()) {
            if (offset > line - r.firstLine)
                break;
            y = top * r.scale + r.blockTop;
        }
        int result = 0;
        for (const int t : r.tops) {
            if (t > y + 0.5)
                break;
            result = t;
        }
        return result;
    }

private:
    const Row &at(int row) const { return m_source->m_rows[size_t(row)]; }
    const Row &rendered(int row) { return m_source->rendered(row); }
    MarkdownSource *m_source;
};

MarkdownSource::MarkdownSource(const QString &text, const Options &options, int addedLine)
    : m_text(text)
    , m_options(options)
    , m_addedLine(addedLine)
    , m_source(std::make_unique<Rows>(this))
    , m_downloads(std::make_shared<KeptDownloads>(downloadLimit))
    , m_context(std::make_unique<RenderContext>())
{
    m_lineStarts.push_back(0);
    for (qsizetype i = text.indexOf(u'\n'); i >= 0; i = text.indexOf(u'\n', i + 1))
        m_lineStarts.push_back(int(i + 1));
    m_title = titleOf(text);
    indexChoices();
}

QString MarkdownSource::titleOf(const QString &markdown)
{
    const QByteArray utf8 = markdown.toUtf8();
    const rust::Vec<core::Heading> headings = core::outline(rust::Str(utf8.constData(), utf8.size()));
    if (headings.empty())
        return {};
    return QString::fromUtf8(headings.front().text.data(), qsizetype(headings.front().text.size())).simplified();
}

MarkdownSource::~MarkdownSource() = default;

void MarkdownSource::setOptions(const Options &options)
{
    m_options = options;
    indexChoices();
    matchGroupChoices();
}

bool MarkdownSource::isPending() const
{
    return std::any_of(m_rows.begin(), m_rows.end(), [](const Row &row) { return row.pending; })
           || std::any_of(m_notes.begin(), m_notes.end(), [](const Note &note) { return note.pending; });
}

void MarkdownSource::picturesArrived()
{
    if (isPending())
        m_arrived = true;
}

void MarkdownSource::forEachWaitingBlock(const std::function<void(const RenderedBlock &)> &f) const
{
    // (A block waiting for something is never let go: block() only reads it.)
    for (const Row &row : m_rows) {
        if (row.pending && row.made)
            f(*block(row));
        // Text beside a figure is made with it, as the figure's.
        for (const Row::Beside &b : row.beside) {
            if (b.block && m_rows[size_t(b.row)].pending)
                f(*b.block);
        }
    }
    // A footnote at a page's foot is rendered apart from its row.
    for (const Note &note : m_notes) {
        if (note.pending && note.rendered)
            f(*note.rendered);
    }
}

int MarkdownSource::diagramsDrawing() const
{
    int count = 0;
    forEachWaitingBlock([&](const RenderedBlock &b) { count += bool(b.diagramWanted()); });
    return count;
}

int MarkdownSource::mathDrawing() const
{
    int count = 0;
    forEachWaitingBlock([&](const RenderedBlock &b) { count += bool(b.hasPendingMath()); });
    return count;
}

bool MarkdownSource::picturesIn() const
{
    if (!m_options.remoteImages)
        return false;
    bool in = false;
    const RemoteImages &remote = RemoteImages::instance();
    forEachWaitingBlock([&](const RenderedBlock &b) {
        for (const QString &address : b.remoteUrls()) {
            const RemoteImages::State state = remote.state(QUrl(address));
            in = in || state == RemoteImages::State::Loaded || state == RemoteImages::State::Failed;
        }
    });
    return in;
}

QList<QUrl> MarkdownSource::downloading() const
{
    QList<QUrl> result;
    if (!m_options.remoteImages)
        return result;
    QSet<QString> seen;
    const RemoteImages &remote = RemoteImages::instance();
    forEachWaitingBlock([&](const RenderedBlock &b) {
        for (const QString &address : b.remoteUrls()) {
            if (seen.contains(address))
                continue;
            seen.insert(address);
            const QUrl url(address);
            if (remote.state(url) == RemoteImages::State::Loading)
                result.append(url);
        }
    });
    return result;
}

namespace {

// Where `needle` is next in `text` from a place, for places that only go
// forward: each part of the text is searched once, however many places are
// asked about.
class NextOf
{
public:
    NextOf(const QString &text, QLatin1StringView needle)
        : m_text(text)
        , m_needle(needle)
    {
    }
    // The first at or after `from` (not before the last asked about), or -1.
    qsizetype from(qsizetype from)
    {
        if (m_found == unsearched || (m_found >= 0 && m_found < from))
            m_found = m_text.indexOf(m_needle, from);
        return m_found;
    }

private:
    static constexpr qsizetype unsearched = -2;
    const QString &m_text;
    QLatin1StringView m_needle;
    qsizetype m_found = unsearched;
};

// The links <a ... href="ADDRESS" ...>TEXT</a> of `html` (as the pattern
// <a\s[^>]*?href="([^"]*)"[^>]*>(.*?)</a> finds them, all of the text taken
// as one line), in order: `found` is told where each ends and its address
// and text as written. Linear: the pattern searched to the end from each
// link that never closes.
template<typename Found>
void forEachLink(const QString &html, Found &&found)
{
    const qsizetype n = html.size();
    NextOf open(html, QLatin1StringView("<a")), tagEnd(html, QLatin1StringView(">")),
        href(html, QLatin1StringView("href=\"")), quote(html, QLatin1StringView("\"")),
        afterQuote(html, QLatin1StringView(">")), close(html, QLatin1StringView("</a>"));
    const auto space = [](QChar c) {
        return c == u' ' || c == u'\t' || c == u'\n' || c == u'\v' || c == u'\f' || c == u'\r';
    };
    for (qsizetype from = 0;;) {
        const qsizetype a = open.from(from);
        if (a < 0)
            return;
        from = a + 1;
        if (a + 2 >= n || !space(html.at(a + 2)))
            continue;
        // href=" before the tag's first '>'; its value up to the next quote,
        // the tag up to the next '>' after it; the text up to the next </a>.
        // (When one of these is missing, so is it for any later href=" in
        // the tag: the pattern's other tries fail too.)
        const qsizetype limit = tagEnd.from(a + 3);
        const qsizetype h = href.from(a + 3);
        if (limit < 0 || h < 0 || h + 6 > limit)
            continue;
        const qsizetype q = quote.from(h + 6);
        if (q < 0)
            continue;
        const qsizetype e = afterQuote.from(q + 1);
        if (e < 0)
            continue;
        const qsizetype c = close.from(e + 1);
        if (c < 0)
            continue;
        found(c + 4, QStringView(html).mid(h + 6, q - h - 6), QStringView(html).mid(e + 1, c - e - 1));
        from = c + 4;
    }
}

// Each link of `html` that gets its address printed (withLinkAddresses):
// `replace` is told its address as shown and gives what goes after the link.
template<typename Replace>
QString afterLinks(const QString &html, Replace &&replace)
{
    if (!html.contains(QLatin1String("<a ")))
        return html;
    QString out;
    qsizetype at = 0;
    forEachLink(html, [&](qsizetype end, QStringView address, QStringView linkText) {
        out += QStringView(html).mid(at, end - at);
        at = end;
        // The address as written (the attribute's entities decoded).
        const QString href = plainTextOfHtml(address.toString()).trimmed();
        if (href.isEmpty() || href.startsWith(u'#'))
            return;
        const QString text = plainTextOfHtml(linkText.toString()).trimmed();
        const QString shown = QUrl::fromPercentEncoding(href.toUtf8());
        // An autolink: its text is the address, perhaps without the scheme
        // that linkify or the mail link added.
        static const QRegularExpression scheme(QStringLiteral("^(?:[a-zA-Z][a-zA-Z0-9+.-]*://|mailto:)"));
        QString bare = shown;
        bare.remove(scheme);
        if (!text.isEmpty() && (text == href || text == shown || text == bare))
            return;
        out += replace(shown);
    });
    out += QStringView(html).mid(at);
    return out;
}

// The name of the footnote a link's address is made (Options::linkFootnotes).
QString linkNoteName(int number)
{
    return QStringLiteral("vnlink-%1").arg(number);
}

} // namespace

QString MarkdownSource::withLinkAddresses(const QString &html, QStringList *added)
{
    return afterLinks(html, [&](const QString &shown) {
        if (added)
            added->append(QStringLiteral(" (") + shown + u')');
        return QStringLiteral(" (") + shown.toHtmlEscaped() + u')';
    });
}

namespace {

rust::Vec<core::Block> parseBlocks(const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    return core::blocks(rust::Str(utf8.constData(), utf8.size()), MarkdownModel::options());
}

QString htmlOf(const core::Block &block)
{
    return QString::fromUtf8(block.html.data(), qsizetype(block.html.size()));
}

// The text after `prefix` in a footnote definition's HTML (see the core's
// renderer): its name, as its references link to it ("#fn-name").
const QLatin1String footnotePrefix("<div class=\"footnote\"><a name=\"fn-");

QString footnoteName(const QString &html)
{
    if (!html.startsWith(footnotePrefix))
        return {};
    const qsizetype end = html.indexOf(u'"', footnotePrefix.size());
    return end < 0 ? QString() : html.mid(footnotePrefix.size(), end - footnotePrefix.size());
}

// The footnotes an HTML block refers to, in order.
QStringList footnotesUsed(const QString &html)
{
    static const QRegularExpression reference(QStringLiteral("<sup><a href=\"#fn-([^\"]*)\">"));
    QStringList names;
    for (auto it = reference.globalMatch(html); it.hasNext();)
        names.append(it.next().captured(1));
    return names;
}

// Whether a block of `blocks` runs from before `line` to it or past it.
bool spans(const rust::Vec<core::Block> &blocks, int line)
{
    return std::any_of(blocks.begin(), blocks.end(), [line](const core::Block &block) {
        return int(block.first_line) < line && int(block.last_line) >= line;
    });
}

} // namespace

QString MarkdownSource::selectionText(const QString &document, int from, int to, int *addedLine)
{
    *addedLine = -1;
    from = qBound(0, from, int(document.size()));
    to = qBound(from, to, int(document.size()));
    QString selection = document.mid(from, to - from);
    // Reference links and footnotes are written in brackets.
    if (!selection.contains(u'['))
        return selection;

    std::vector<int> starts{0};
    for (qsizetype i = document.indexOf(u'\n'); i >= 0; i = document.indexOf(u'\n', i + 1))
        starts.push_back(int(i + 1));
    const auto lineStart = [&](size_t line) { return line < starts.size() ? starts[line] : int(document.size()); };

    // The definitions outside the selection: of links (hidden blocks) and of
    // footnotes. One whose first line is in it is all in it: it ends after
    // the definition if it ends in one (not cut short, nor added again).
    QString links;
    QList<std::pair<QString, QString>> notes; // (name, definition)
    static const QRegularExpression linkDefinition(QStringLiteral("^ {0,3}\\[(?!\\^)"));
    const rust::Vec<core::Block> blocks = parseBlocks(document);
    const auto definitionOf = [&](const core::Block &block, QString *name) {
        const int begin = lineStart(block.first_line);
        QString definition = document.mid(begin, lineStart(block.last_line + 1) - begin);
        if (!definition.endsWith(u'\n'))
            definition += u'\n';
        if (block.kind == core::BlockKind::Hidden)
            return linkDefinition.match(definition).hasMatch() ? definition : QString();
        *name = footnoteName(htmlOf(block));
        return name->isEmpty() ? QString() : definition;
    };
    for (const core::Block &block : blocks) {
        const int begin = lineStart(block.first_line);
        const int end = lineStart(block.last_line + 1);
        QString name;
        if (begin >= from && begin < to && end > to && !definitionOf(block, &name).isEmpty())
            to = end;
    }
    selection = document.mid(from, to - from);
    for (const core::Block &block : blocks) {
        const int begin = lineStart(block.first_line);
        if (begin >= from && begin < to)
            continue; // In the selection already (its first line, so all of it).
        QString name;
        const QString definition = definitionOf(block, &name);
        if (definition.isEmpty())
            continue;
        if (name.isEmpty())
            links += definition;
        else
            notes.append({name, definition});
    }
    if (links.isEmpty() && notes.isEmpty())
        return selection;

    // The selection, then each part after a blank line.
    const auto append = [&](const QStringList &parts, int *added) {
        QString text = selection;
        if (!text.endsWith(u'\n'))
            text += u'\n';
        *added = int(text.count(u'\n'));
        for (const QString &part : parts) {
            if (!text.endsWith(QLatin1String("\n\n")) && !text.endsWith(QLatin1String("\n\r\n")))
                text += u'\n';
            text += part;
        }
        return text;
    };

    // Which footnotes are used: rendered with all of them after it, the
    // selection's references, in order, and theirs.
    QStringList used;
    QSet<QString> isUsed; // (Looked up by name: thousands of notes.)
    const auto use = [&](const QString &name) {
        if (!isUsed.contains(name)) {
            isUsed.insert(name);
            used.append(name);
        }
    };
    if (!notes.isEmpty()) {
        QStringList all;
        for (const auto &[name, definition] : std::as_const(notes))
            all.append(definition);
        int added = 0;
        const rust::Vec<core::Block> blocks = parseBlocks(append(all, &added));
        if (spans(blocks, added))
            return selection;
        QHash<QString, QStringList> uses; // Of each added definition
        for (const core::Block &block : blocks) {
            const QString html = htmlOf(block);
            if (int(block.first_line) < added) {
                for (const QString &name : footnotesUsed(html))
                    use(name);
            } else if (const QString name = footnoteName(html); !name.isEmpty()) {
                uses.insert(name, footnotesUsed(html));
            }
        }
        for (qsizetype i = 0; i < used.size(); ++i) {
            for (const QString &name : uses.value(used.at(i)))
                use(name);
        }
    }
    QHash<QString, QString> definitions; // The first of each name
    for (const auto &[name, definition] : std::as_const(notes))
        definitions.tryEmplace(name, definition);
    QStringList parts;
    for (const QString &name : std::as_const(used)) {
        if (const auto it = definitions.constFind(name); it != definitions.cend())
            parts.append(*it);
    }
    if (!links.isEmpty())
        parts.append(links);
    if (parts.isEmpty())
        return selection;
    int added = 0;
    const QString text = append(parts, &added);
    if (spans(parseBlocks(text), added))
        return selection;
    *addedLine = added;
    return text;
}

// The renderer's context for a column `width` units wide and `height` high,
// at a text size: body text in whole units (pixels), and how many there are
// to a point (the scale the pages are drawn at).
RenderContext MarkdownSource::context(const Options &options, qreal width, int height, qreal *scale)
{
    const TextSizes sizes = options.sizes.resolved();
    const QFont text = theme::textFont();
    const qreal points = sizes.body;
    const qreal pixels = qMax(1, qRound(points * unitsPerInch / 72));
    *scale = pixels / points;
    RenderContext ctx;
    ctx.baseDirectory = options.baseDirectory;
    ctx.font = pixelFont(text, pixels);
    ctx.codeFont = pixelFont(theme::editorFont(), sizes.code * *scale);
    if (!options.sizes.scale) {
        // (Scaled, the style sheet sizes them from the body as the Visual view does.)
        ctx.heading1Pixels = sizes.heading1 * *scale;
        ctx.heading2Pixels = sizes.heading2 * *scale;
        ctx.heading3Pixels = sizes.heading3 * *scale;
        ctx.heading4Pixels = sizes.heading4 * *scale;
        ctx.tablePixels = sizes.table * *scale;
        ctx.footnotePixels = sizes.footnote * *scale;
    }
    switch (options.codeLines) {
    case CodeLines::Wrap:
        ctx.codeLines = RenderContext::CodeLines::Wrap;
        break;
    case CodeLines::Shrink:
        ctx.codeLines = RenderContext::CodeLines::Shrink;
        break;
    case CodeLines::Cut:
        ctx.codeLines = RenderContext::CodeLines::Cut;
        break;
    }
    ctx.codeLineNumbers = options.codeLineNumbers;
    ctx.codeColors = options.codeColors;
    ctx.codeShading = options.codeShading;
    // As VisualView::bodyLineHeightRatio.
    const qreal base = proportionBase(ctx.font);
    const qreal factor = Settings::instance().value(key::textLineHeight).toDouble();
    ctx.lineHeight = base > 0 ? qRound(pixels * factor) / base : factor;
    ctx.codeLineHeight = Settings::instance().value(key::lineSpacing).toDouble();
    ctx.width = width;
    ctx.justify = options.justifyText ? justify::Mode::Paragraph : justify::Mode::Off;
    ctx.devicePixelRatio = pictureRatio;
    // A dark diagram on white paper would waste ink: the light one instead.
    const QString mermaid = Settings::instance().text(key::mermaidTheme);
    ctx.mermaidTheme = mermaid == QLatin1String("dark") ? QStringLiteral("default") : mermaid;
    ctx.diagramsOnPaper = true;
    // As on screen: N pt of diagram text is as big as N pt of body text.
    ctx.diagramFontSize = Settings::instance().number(key::diagramFontSize) * *scale;
    // The web pictures of a document the user agreed to, as the Visual view
    // shows them: those not in yet are downloaded, and waited for.
    ctx.pictures.allowRare = options.rareImages;
    ctx.allowRemoteImages = options.remoteImages;
    ctx.requestRemoteImages = options.remoteImages;
    // Pictures fit the column, and its height (with room around them: two
    // lines, and as much as the Visual view's strip, which blocks kept room
    // for before it was drawn over the space above them).
    ctx.figureWidth = 0;
    ctx.figureHeight = qMax<qreal>(base, height - RenderedBlock::stripHeight(ctx) - 2 * base * ctx.lineHeight);
    ctx.overflow = false;
    ctx.picturesLater = false;
    return ctx;
}

namespace {

QString tr(const char *text, const char *disambiguation = nullptr, int n = -1)
{
    return QCoreApplication::translate("vn::print::MarkdownSource", text, disambiguation, n);
}

QString plainOf(const QString &html)
{
    return plainTextOfHtml(html).simplified();
}

// The title in a Mermaid diagram's front matter ("---\ntitle: X\n---").
QString diagramTitle(const QString &code)
{
    const QStringList lines = code.split(u'\n');
    int i = 0;
    while (i < lines.size() && lines.at(i).trimmed().isEmpty())
        ++i;
    if (i >= lines.size() || lines.at(i).trimmed() != QLatin1String("---"))
        return {};
    for (++i; i < lines.size() && lines.at(i).trimmed() != QLatin1String("---"); ++i) {
        const QString line = lines.at(i).trimmed();
        if (!line.startsWith(QLatin1String("title:")))
            continue;
        QString title = line.mid(6).trimmed();
        if (title.size() >= 2 && (title.startsWith(u'"') || title.startsWith(u'\'')) && title.endsWith(title.front()))
            title = title.mid(1, title.size() - 2);
        return title;
    }
    return {};
}

// `html` with `text` after its last paragraph's or item's text.
QString withMention(const QString &html, const QString &text)
{
    qsizetype at = -1;
    for (const char *end : {"</p>", "</li>", "</blockquote>"})
        at = qMax(at, html.lastIndexOf(QLatin1String(end)));
    if (at < 0)
        return html;
    return QString(html).insert(at, text.toHtmlEscaped());
}

core::Block htmlBlock(const QString &html)
{
    core::Block block;
    block.kind = core::BlockKind::Html;
    const QByteArray utf8 = html.toUtf8();
    block.html = rust::String(utf8.constData(), size_t(utf8.size()));
    return block;
}

// A rule over the footnotes at a column's foot: a short line.
const QColor footnoteRuleColor(0xa0, 0xa0, 0xa0);

} // namespace

QList<std::pair<int, QString>> MarkdownSource::mentions() const
{
    QList<std::pair<int, QString>> result;
    for (const Row &row : m_rows) {
        if (!row.mention.isEmpty())
            result.append({row.firstLine, QStringLiteral(" (") + row.mention.join(QStringLiteral(", ")) + u')'});
    }
    return result;
}

// The file's name in a picture's address.
static QString fileNameOf(const QString &address)
{
    static const QRegularExpression after(QStringLiteral("[?#]"));
    return address.left(address.indexOf(after)).section(u'/', -1);
}

// The part of an item's id from its block's source.
static QString sourceHash(const QString &source)
{
    // (Kept: Qt may load its cryptography anew for each one made, 70 us for a
    // hash that takes 1.)
    thread_local QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.reset();
    hash.addData(source.toUtf8());
    return QString::fromLatin1(hash.result().toHex().left(8));
}

QList<MarkdownSource::DocumentItem> MarkdownSource::documentItems(const QString &text, const Options &options)
{
    Options own = options;
    own.documentItems.reset();
    own.documentLine = 0;
    MarkdownSource source(text, own);
    source.parse();
    QList<DocumentItem> result;
    result.reserve(source.m_items.size());
    for (int i = 0; i < source.m_items.size(); ++i) {
        const Item &item = source.m_items.at(i);
        DocumentItem d;
        d.id = item.id;
        d.earlierId = source.m_earlierIds.value(i);
        d.firstLine = item.firstLine;
        d.lastLine = item.lastLine;
        d.sourceHash = sourceHash(source.sourceOfLines(item.firstLine, item.lastLine));
        d.part = item.part;
        result.append(d);
    }
    return result;
}

namespace {
qsizetype pictureLimitBytes = MarkdownSource::pictureLimit;
qsizetype keptPageLimitBytes = -1; // -1: half pictureLimitBytes
}

void MarkdownSource::setPictureLimitKiB(int kib)
{
    pictureLimitBytes = kib < 0 ? pictureLimit : qsizetype(kib) * 1024;
}

void MarkdownSource::setKeptPageLimitKiB(int kib)
{
    keptPageLimitBytes = kib < 0 ? -1 : qsizetype(kib) * 1024;
}

bool MarkdownSource::keepPage(int index) const
{
    QList<int> keys;
    qsizetype bytes = 0;
    for (const int key : pageKeys(index)) {
        if (key < 0 || m_keptPages.contains(key)
            || folding::diagramLanguage(m_rows[size_t(key)].block) == folding::DiagramLanguage::None)
            continue;
        // (Ready: made, and not waiting, as pageWaits just found.)
        const Row &row = m_rows[size_t(key)];
        if (!row.rendered || row.rendered->isPending())
            return false;
        keys.append(key);
        bytes += heldBytesOf(key);
    }
    const qsizetype limit = keptPageLimitBytes < 0 ? pictureLimitBytes / 2 : keptPageLimitBytes;
    if (m_keptPageBytes + bytes > limit)
        return false;
    for (const int key : std::as_const(keys))
        m_keptPages.insert(key);
    m_keptPageBytes += bytes;
    return true;
}

void MarkdownSource::releaseKeptPages() const
{
    m_keptPages.clear();
    m_keptPageBytes = 0;
    trimPictures();
}

const MarkdownSource::Kept &MarkdownSource::kept(int key) const
{
    if (key >= 0)
        return m_rows[size_t(key)];
    return m_notes[size_t(-1 - key)];
}

template<typename F>
void MarkdownSource::forEachBlock(int key, F &&f) const
{
    const auto each = [&](const std::shared_ptr<RenderedBlock> &b) {
        if (b)
            f(*b);
    };
    if (key < 0) {
        each(m_notes[size_t(-1 - key)].rendered);
        return;
    }
    const Row &row = m_rows[size_t(key)];
    each(row.rendered);
    each(row.caption);
    for (const Row::Cell &cell : row.cells)
        each(cell.text);
    for (const Row::Beside &b : row.beside)
        each(b.block);
}

qsizetype MarkdownSource::heldBytesOf(int key) const
{
    qsizetype bytes = 0;
    forEachBlock(key, [&](const RenderedBlock &b) { bytes += b.heldPictureBytes(); });
    return bytes;
}

void MarkdownSource::touchPictures(int key) const
{
    const Kept &k = kept(key);
    if (k.holding) {
        m_holding.erase(k.holdingAt);
        k.holding = false;
    }
    m_heldBytes -= k.heldBytes;
    k.heldBytes = heldBytesOf(key);
    if (k.heldBytes <= 0)
        return;
    k.holdingAt = m_holding.insert(m_holding.end(), key);
    k.holding = true;
    m_heldBytes += k.heldBytes;
}

void MarkdownSource::touchPictures(const Row &row) const
{
    touchPictures(int(&row - m_rows.data()));
}

void MarkdownSource::trimPictures() const
{
    while (m_heldBytes > pictureLimitBytes && !m_holding.empty()) {
        // (The page being checked is held whole, past the limit if it must
        // be, until it is painted: see pageWaits.)
        const auto it = std::find_if(m_holding.begin(), m_holding.end(), [this](int key) {
            return !m_pinned.contains(key) && !m_keptPages.contains(key);
        });
        if (it == m_holding.end())
            break;
        const int key = *it;
        const Kept &k = kept(key);
        m_holding.erase(it);
        k.holding = false;
        // (Rendered for printing only: no one else holds the blocks.)
        forEachBlock(key, [](RenderedBlock &b) { b.releasePictures(); });
        // What cannot be read again (a diagram's drawing, a download not
        // kept): the blocks go, made again when next used, if they can be
        // (not the last used: it would be made again at once); else it is
        // still held, and counts until it is used again.
        const qsizetype still = heldBytesOf(key);
        if (still > 0 && canLetGo(key) && !m_holding.empty()) {
            letGo(key);
            continue;
        }
        m_heldBytes -= k.heldBytes - still;
        k.heldBytes = still;
    }
}

qsizetype MarkdownSource::pictureBytes() const
{
    qsizetype bytes = 0;
    for (int r = 0; r < int(m_rows.size()); ++r)
        bytes += heldBytesOf(r);
    for (int n = 0; n < int(m_notes.size()); ++n)
        bytes += heldBytesOf(-1 - n);
    return bytes;
}

bool MarkdownSource::remakeable(const RenderedBlock &block) const
{
    // Waiting for a picture or diagram: made again when it comes. A diagram
    // the diagrams' cache has lost is drawn again on a worker (pageWaits);
    // files are read again.
    if (block.isPending())
        return false;
    // A web picture shows as it was only if what was downloaded is kept.
    if (!m_laidOut.remoteImages)
        return true;
    const QStringList urls = block.remoteUrls();
    return std::all_of(urls.begin(), urls.end(), [this](const QString &url) { return m_downloads->contains(url); });
}


QImage MarkdownSource::itemPicture(int index, qreal width) const
{
    if (index < 0 || index >= m_items.size() || size_t(index) >= m_itemRows.size())
        return {};
    const Row &row = m_rows[size_t(m_itemRows[size_t(index)])];
    if (!row.made || m_items.at(index).kind == Item::Kind::Table)
        return {};
    if (row.group >= 0) {
        const int place = m_items.at(index).placeInGroup;
        if (place < 0 || size_t(place) >= row.cells.size())
            return {};
        const std::shared_ptr<const RenderedBlock> held = block(row);
        return held->groupImage(place, width > 0 ? width * m_scale : row.cells[size_t(place)].picture.width());
    }
    const QList<QImage> pictures = block(row)->picturePreviews();
    touchPictures(row);
    trimPictures();
    return pictures.value(row.item == index ? 0 : m_items.at(index).part);
}

namespace {

// Text that reads as itself in a picture's description: what Markdown
// would take as markup escaped with a backslash (an "&" only where it
// would start a character reference).
QString escapedDescription(const QString &text)
{
    static const QString special = QStringLiteral("\\[]*_`~$<");
    static const QRegularExpression reference(QStringLiteral("&#?[A-Za-z0-9]+;"));
    QString out;
    out.reserve(text.size() + 8);
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (special.contains(c)
            || (c == u'&' && reference.match(text, i, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption).hasMatch()))
            out += u'\\';
        out += c;
    }
    return out;
}

} // namespace

std::optional<MarkdownSource::Replacement> MarkdownSource::describePicture(const QString &text, const QString &description,
                                                                          int from, int to, int nth)
{
    if (to < 0)
        to = int(text.size());
    const QByteArray utf8 = text.toUtf8();
    const rust::Vec<core::PictureSpan> spans
        = core::picture_spans(rust::Str(utf8.constData(), size_t(utf8.size())), MarkdownModel::options());
    const auto picture = std::find_if(spans.begin(), spans.end(), [&](const core::PictureSpan &s) {
        return int(s.start) >= from && int(s.start) < to && nth-- == 0;
    });
    if (picture == spans.end())
        return std::nullopt;
    const int end = int(picture->end);
    const int altStart = int(picture->alt_start);
    const int altEnd = int(picture->alt_end);
    Replacement r;
    r.from = altStart;
    r.to = altEnd;
    r.address = QString::fromUtf8(picture->dest.data(), qsizetype(picture->dest.size()));
    if (picture->html) {
        // <img ... alt="description" ...>: in place of its alt attribute
        // (with a value or not), or a new one after "<img".
        const QString attribute = QStringLiteral("alt=\"") + description.toHtmlEscaped() + u'"';
        r.text = altStart == altEnd ? u' ' + attribute : attribute;
        return r;
    }
    // ![description](address), ![description][label], ![label][] or
    // ![label] (the last two name a definition by their text, which then
    // goes after it as the label).
    r.text = escapedDescription(description);
    const QString label = text.mid(altStart, altEnd - altStart);
    const QStringView after = QStringView(text).mid(altEnd + 1, end - altEnd - 1);
    if (after.isEmpty()) {
        r.text += QStringLiteral("][") + label; // ![label] -> ![description][label]
    } else if (after == QLatin1String("[]")) {
        r.to = altEnd + 3; // ![label][] -> ![description][label]
        r.text += QStringLiteral("][") + label + u']';
    }
    return r;
}

QString MarkdownSource::idKey(const QString &id)
{
    const QStringList parts = id.split(u'-');
    return parts.size() == 3 ? parts.at(0) + u'-' + parts.at(2) : QString();
}

// Looking each item's choices up among all of them is quadratic with
// thousands of both: they are indexed once, as they are set.
void MarkdownSource::indexChoices()
{
    m_choicesById.clear();
    m_choicesByKey.clear();
    for (qsizetype i = 0; i < m_options.items.size(); ++i) {
        const QString &id = m_options.items.at(i).id;
        m_choicesById.tryEmplace(id, i);
        if (const QString key = idKey(id); !key.isEmpty()) {
            auto &[first, count] = m_choicesByKey[key];
            if (count++ == 0)
                first = i;
        }
    }
}

ItemChoices MarkdownSource::choicesFor(int index, QString *foundId) const
{
    if (foundId)
        foundId->clear();
    ItemChoices none;
    if (index < 0 || index >= m_items.size())
        return none;
    const QString &id = m_items.at(index).id;
    none.id = id;
    if (m_options.items.isEmpty())
        return none;
    const auto found = [&](ItemChoices c) {
        if (foundId)
            *foundId = c.id;
        c.id = id;
        return c;
    };
    if (const auto it = m_choicesById.constFind(id); it != m_choicesById.cend())
        return found(m_options.items.at(*it));
    // A picture's id as it was made before.
    const QString earlier = m_earlierIds.value(index);
    if (!earlier.isEmpty()) {
        if (const auto it = m_choicesById.constFind(earlier); it != m_choicesById.cend())
            return found(m_options.items.at(*it));
    }
    // The document changed before it: the same kind and hash, if only one
    // item and one set of choices have them.
    for (const QString &mine : {idKey(id), idKey(earlier)}) {
        if (mine.isEmpty() || m_itemKeys.value(mine) != 1)
            continue;
        if (const auto it = m_choicesByKey.constFind(mine); it != m_choicesByKey.cend() && it->second == 1)
            return found(m_options.items.at(it->first));
    }
    return none;
}

ItemChoices MarkdownSource::groupChoicesFor(int group, QString *foundId) const
{
    if (foundId)
        foundId->clear();
    ItemChoices choices;
    if (group < 0 || group >= m_groups.size())
        return choices;
    if (const qsizetype at = m_groupChoices.value(group, -1); at >= 0) {
        choices = m_options.items.at(at);
        if (foundId)
            *foundId = choices.id;
    }
    choices.id = m_groups.at(group).id;
    return choices;
}

// Which choices are each group's: those with its id, else those of a group
// of the same pictures elsewhere, else those of the group that had most of
// its pictures (some were added, or taken out). Each goes to one group.
void MarkdownSource::matchGroupChoices()
{
    m_groupChoices.assign(m_groups.size(), -1);
    if (m_groups.isEmpty())
        return;
    QHash<QString, int> byId;
    QMultiHash<QString, int> byKey;
    QMultiHash<QString, int> byPicture;
    for (int g = 0; g < m_groups.size(); ++g) {
        byId.insert(m_groups.at(g).id, g);
        byKey.insert(idKey(m_groups.at(g).id), g);
        for (const int item : m_groups.at(g).pictures)
            byPicture.insert(idKey(m_items.at(item).id), g);
    }
    QList<qsizetype> left;
    for (qsizetype i = 0; i < m_options.items.size(); ++i) {
        const QString &id = m_options.items.at(i).id;
        if (!id.startsWith(QLatin1String("group-")))
            continue;
        if (const int g = byId.value(id, -1); g >= 0 && m_groupChoices.at(g) < 0)
            m_groupChoices[g] = i;
        else
            left.append(i);
    }
    for (qsizetype i = 0; i < left.size(); ++i) {
        for (const int g : byKey.values(idKey(m_options.items.at(left.at(i)).id))) {
            if (m_groupChoices.at(g) >= 0)
                continue;
            m_groupChoices[g] = left.at(i);
            left.removeAt(i--);
            break;
        }
    }
    std::vector<std::tuple<int, int, qsizetype>> shared; // (less, in how many pictures; group; choices)
    for (const qsizetype i : std::as_const(left)) {
        QMap<int, int> counts;
        for (const QString &id : m_options.items.at(i).members) {
            for (const int g : byPicture.values(idKey(id)))
                ++counts[g];
        }
        for (auto it = counts.cbegin(); it != counts.cend(); ++it)
            shared.emplace_back(-it.value(), it.key(), i);
    }
    std::stable_sort(shared.begin(), shared.end());
    QSet<qsizetype> taken;
    for (const auto &[count, g, i] : shared) {
        if (m_groupChoices.at(g) >= 0 || taken.contains(i))
            continue;
        m_groupChoices[g] = i;
        taken.insert(i);
    }
}

bool MarkdownSource::isSideBySide(int group) const
{
    return groupChoicesFor(group).together.value_or(m_options.picturesTogether) != PicturesOnPaper::FullSize;
}

// The pictures of a group that print side by side, in the order they do: by
// choice, one that the choice does not know (added since) after the one
// before it in the document.
QList<int> MarkdownSource::shownIn(int group) const
{
    const QList<int> &pictures = m_groups.at(group).pictures;
    const ItemChoices choices = groupChoicesFor(group);
    QList<int> order;
    if (choices.order.isEmpty()) {
        order = pictures;
    } else {
        // By its id; else by what it shows, if no other of the order is it
        // (the same picture may stand in a group twice).
        QHash<QString, int> byId;
        for (const int item : pictures)
            byId.insert(m_items.at(item).id, item);
        QMultiHash<QString, int> byKey;
        const QSet<QString> named(choices.order.cbegin(), choices.order.cend());
        for (auto it = pictures.crbegin(); it != pictures.crend(); ++it) { // (The last put in is found first.)
            if (const QString &id = m_items.at(*it).id; !named.contains(id))
                byKey.insert(idKey(id), *it);
        }
        for (const QString &id : choices.order) {
            int item = byId.value(id, -1);
            if (item < 0 && byKey.contains(idKey(id)))
                item = byKey.take(idKey(id));
            if (item >= 0 && !order.contains(item))
                order.append(item);
        }
        for (qsizetype i = 0; i < pictures.size(); ++i) {
            if (!order.contains(pictures.at(i)))
                order.insert(i == 0 ? 0 : order.indexOf(pictures.at(i - 1)) + 1, pictures.at(i));
        }
    }
    order.removeIf([this](int item) { return choicesFor(item).outOfGroup; });
    return order;
}

void MarkdownSource::planGroups()
{
    for (int g = 0; g < m_groups.size(); ++g) {
        m_groups[g].sideBySide = isSideBySide(g);
        m_groups[g].shown = m_groups.at(g).sideBySide ? shownIn(g) : QList<int>();
    }
}

// Whether other pictures print side by side than the rows are made for (the
// order alone is no matter for the rows).
bool MarkdownSource::planChanged() const
{
    for (int g = 0; g < m_groups.size(); ++g) {
        const bool now = isSideBySide(g);
        if (now != m_groups.at(g).sideBySide)
            return true;
        if (!now)
            continue;
        QList<int> before = m_groups.at(g).shown;
        QList<int> after = shownIn(g);
        std::sort(before.begin(), before.end());
        std::sort(after.begin(), after.end());
        if (before != after)
            return true;
    }
    return false;
}

QList<MarkdownSource::Gap> MarkdownSource::gapsOn(int page) const
{
    QList<Gap> gaps;
    for (const Group &group : m_groups) {
        for (qsizetype i = 1; i < group.shown.size(); ++i) {
            const Item &left = m_items.at(group.shown.at(i - 1));
            const Item &right = m_items.at(group.shown.at(i));
            if (left.page != page || right.page != page || left.groupRow != right.groupRow || left.groupRow < 0)
                continue;
            const qreal top = qMin(left.rect.top(), right.rect.top());
            gaps.append({group.shown.at(i - 1), group.shown.at(i),
                         QRectF(left.rect.right(), top, right.rect.left() - left.rect.right(),
                                qMax(left.rect.bottom(), right.rect.bottom()) - top)});
        }
    }
    return gaps;
}

QList<QRectF> MarkdownSource::groupSketch(int group, int page, const Options &options)
{
    QList<QRectF> rects(group >= 0 && group < m_groups.size() ? m_groups.at(group).pictures.size() : 0);
    const auto part = rects.isEmpty() ? QList<Group::Part>::const_iterator()
                                      : std::find_if(m_groups.at(group).parts.cbegin(), m_groups.at(group).parts.cend(),
                                                     [page](const Group::Part &p) { return p.page == page; });
    if (rects.isEmpty() || part == m_groups.at(group).parts.cend() || !m_madeContext)
        return rects;
    const Options now = m_options;
    setOptions(options);
    const GroupLayout layout = layOutGroup(group, *m_madeContext, true);
    setOptions(now);
    for (const Row::Cell &cell : layout.cells) {
        const QRectF rect(QPointF(layout.x + cell.picture.left(), cell.picture.top()) / m_scale + part->origin,
                          cell.picture.size() / m_scale);
        // (Of a group on more pages: what is on the others does not show.)
        if (m_groups.at(group).parts.size() == 1
            || (rect.top() >= part->rect.top() - 1 && rect.bottom() <= part->rect.bottom() + 1))
            rects[m_groups.at(group).pictures.indexOf(cell.item)] = rect;
    }
    return rects;
}

bool MarkdownSource::isSideways(int index) const
{
    return index >= 0 && index < int(m_pages.size()) && m_pages[size_t(index)].sideways;
}

std::optional<QMarginsF> MarkdownSource::sidewaysMargins(int index) const
{
    if (!isSideways(index))
        return std::nullopt;
    return m_sidewaysMargins;
}

int MarkdownSource::noteRule() const
{
    return qCeil(proportionBase(m_context->font) * m_context->lineHeight * 0.8);
}

MarkdownSource::Note &MarkdownSource::note(int index)
{
    static Note none;
    if (index < 0 || index >= int(m_notes.size()))
        return none;
    Note &n = m_notes[size_t(index)];
    if (n.stale) {
        n.stale = false;
        const core::Block block = n.row >= 0 ? m_rows[size_t(n.row)].block : htmlBlock(n.html);
        unlist(-1 - index);
        n.rendered = RenderedBlock::create(block, n.row >= 0 ? sourceOf(m_rows[size_t(n.row)]) : QString(), *m_context);
        ++m_renderCount;
        n.madeIn = remakeable(*n.rendered) ? m_madeContext : nullptr;
        n.pending = n.rendered->isPending();
        n.height = qCeil(n.rendered->height());
        n.tops = n.rendered->breaks().lineTops;
        if (n.tops.isEmpty())
            n.tops = {0};
        n.tops.front() = 0;
        touchPictures(-1 - index);
        trimPictures();
        if (n.madeIn) {
            list(-1 - index);
            trimBlocks();
        }
    }
    return n;
}

core::Block MarkdownSource::preparedBlock(const Row &row, QStringList *added) const
{
    core::Block block = row.synthetic ? htmlBlock(QString::fromUtf8(row.block.html.data(), qsizetype(row.block.html.size())))
                                      : row.block;
    if (added)
        added->clear();
    QString html = QString::fromUtf8(block.html.data(), qsizetype(block.html.size()));
    const QString before = html;
    // (The options laid out with, which are those set when it is rendered:
    // the same when it is made again.)
    const Options &options = m_laidOut;
    if (row.addresses && options.linkFootnotes) {
        // Each address a footnote, the same number for the same address.
        html = afterLinks(html, [&](const QString &shown) {
            const int number = m_linkNumbers.value(shown);
            return QStringLiteral("<sup><a href=\"#fn-%1\">%2</a></sup>").arg(linkNoteName(number)).arg(number);
        });
    } else if (row.addresses && options.linkAddresses) {
        html = withLinkAddresses(html, added);
    }
    if (!options.taskBoxes && row.tasks) {
        // The boxes (and the space after them) left out: the items' text only.
        static const QRegularExpression box(QStringLiteral("<a class=\"task\" href=\"vn-task:[0-9]*\">[^<]*</a> ?"));
        html.remove(box);
    }
    if (!row.mention.isEmpty())
        html = withMention(html, QStringLiteral(" (") + row.mention.join(QStringLiteral(", ")) + u')');
    if (html != before) {
        const QByteArray utf8 = html.toUtf8();
        block.html = rust::String(utf8.constData(), size_t(utf8.size()));
    }
    return block;
}

std::shared_ptr<RenderedBlock> MarkdownSource::renderCaption(const QString &html, const RenderContext &ctx,
                                                             qreal width) const
{
    RenderContext c = ctx;
    c.width = qMax<qreal>(1, width);
    c.justify = justify::Mode::Off;
    // In the size of footnotes and captions.
    c.font = pixelFont(theme::textFont(), m_laidOut.sizes.resolved().footnote * m_scale);
    c.heading1Pixels = c.heading2Pixels = c.heading3Pixels = c.heading4Pixels = 0;
    return RenderedBlock::create(htmlBlock(html), QString(), c);
}

// The rows' line tops and cuts from what was rendered, in the row (scaled,
// under a caption).
static void takeBreaks(QList<int> &tops, QList<int> &cuts, const RenderedBlock &b, qreal scale, int offset)
{
    const RenderedBlock::Breaks &breaks = b.breaks();
    tops = {0};
    for (qsizetype i = 1; i < breaks.lineTops.size(); ++i)
        tops.append(offset + qRound(breaks.lineTops.at(i) * scale));
    cuts.clear();
    for (const int c : breaks.cuts)
        cuts.append(offset + qRound(c * scale));
}

int MarkdownSource::spaceOf(const Row &row) const
{
    return row.spacing ? m_gapHeight : 0;
}

void MarkdownSource::render(Row &row, const RenderContext &context)
{
    if (row.gap)
        return;
    const int index = int(&row - m_rows.data());
    // Text that was beside a figure is its own again, until the figure takes it.
    for (const Row::Beside &b : row.beside) {
        Row &r = m_rows[size_t(b.row)];
        r.wrapOwner = -1;
        r.tail = false;
        if (r.gap)
            r.height = spaceOf(r);
        else
            r.stale = true;
    }
    row.beside.clear();
    row.besideIn.reset();
    row.wrapOwner = -1;
    row.tail = false;
    row.x = 0;
    row.paintWidth = 0;
    row.caption.reset();
    row.captionHtml.clear();
    row.captionIn.reset();
    row.captionTop = row.blockTop = row.figureBottom = 0;
    row.place = md::Place::InText;
    row.floats = row.shrinks = row.detached = row.sideways = false;
    row.detachedScale = 1;
    row.slices.clear();
    row.refs.clear();
    row.cells.clear();
    row.bands.clear();
    if (row.group >= 0) {
        renderGroup(row, context);
        if (row.detached) {
            row.pieceCuts = row.cuts;
            row.kind = md::RowKind::Gap;
            row.height = 0;
            row.tops = {0};
            row.cuts.clear();
        }
        return;
    }
    if (row.noteDefinition || row.joinedTo >= 0) {
        // At the foot of a column (or in the group it is of) instead.
        row.kind = md::RowKind::Gap;
        row.height = 0;
        row.tops = {0};
        row.cuts.clear();
        return;
    }
    RenderContext ctx = context;
    const core::Block block = preparedBlock(row, &row.added);
    if (row.item >= 0) {
        if (m_items.at(row.item).kind == Item::Kind::Table)
            renderTable(row, ctx, block);
        else
            renderFigure(row, ctx, block);
        findRefs(row);
        if (row.detached) {
            row.pieceCuts = row.cuts;
            row.kind = md::RowKind::Gap;
            row.height = 0;
            row.tops = {0};
            row.cuts.clear();
        }
        return;
    }
    // A numbered equation leaves room for its number at the right (and as
    // much at the left, so that it stays in the middle).
    if (row.equation > 0 && m_options.numberEquations)
        ctx.width = qMax<qreal>(1, ctx.width - 2 * equationRoom());
    const QString source = sourceOf(row);
    // A table fits the column as read mode fits it (as a browser would); one
    // that still cannot is drawn smaller, never cut off.
    const std::string_view html(block.html.data(), block.html.size());
    ctx.overflow = block.kind == core::BlockKind::Html && html.starts_with("<table");
    if (row.equation > 0 && m_options.sidewaysEquations) {
        // Wider than the line: on a sideways page of its own, at its size if it fits.
        RenderContext wide = context;
        wide.overflow = true;
        auto b = RenderedBlock::create(block, source, wide);
        if (b->contentWidth() > context.width + 0.5) {
            ++m_renderCount;
            row.rendered = std::move(b);
            if (remakeable(*row.rendered))
                row.madeIn = std::make_shared<const RenderContext>(wide);
            row.detached = row.sideways = true;
            row.detachedScale = qMin<qreal>(1, m_sidewaysSize.width() * m_scale / row.rendered->contentWidth());
            row.fullHeight = qCeil(row.rendered->height() * row.detachedScale);
            row.pieceCuts.clear();
            row.height = 0;
            row.kind = md::RowKind::Gap;
            row.tops = {0};
            row.cuts.clear();
            return;
        }
    }
    row.rendered = RenderedBlock::create(block, source, ctx);
    ++m_renderCount;
    const RenderedBlock &b = *row.rendered;
    row.pending = b.isPending();
    if (remakeable(b)) {
        // (Most rows: the context the others are rendered in, shared.)
        const bool own = (row.equation > 0 && m_options.numberEquations) || ctx.overflow;
        row.madeIn = own ? std::make_shared<const RenderContext>(ctx) : m_madeContext;
    }
    row.scale = b.contentWidth() > ctx.width + 0.5 ? ctx.width / b.contentWidth() : 1;
    row.height = qCeil(b.height() * row.scale);
    takeBreaks(row.tops, row.cuts, b, row.scale, 0);
    const RenderedBlock::Breaks &breaks = b.breaks();
    row.headerTop = qRound(breaks.headerTop * row.scale);
    row.headerHeight = breaks.table ? qCeil(breaks.headerHeight * row.scale) : 0;

    // The kinds of VisualView's ReadRows.
    const folding::FoldKind fold = folding::classify(row.block).kind;
    if (row.rule && m_options.breakAtRules) {
        // A page break instead: nothing on paper.
        row.kind = md::RowKind::Gap;
        row.height = 0;
        row.tops = {0};
        row.cuts.clear();
    } else if (block.kind == core::BlockKind::Hidden)
        row.kind = md::RowKind::Gap;
    else if (breaks.table)
        row.kind = md::RowKind::Table;
    else if (fold == folding::FoldKind::Figure && b.firstPicture())
        row.kind = md::RowKind::Picture;
    else if (b.kind() == RenderedBlock::Kind::Image)
        row.kind = md::RowKind::Unbreakable;
    else if (fold == folding::FoldKind::Heading || row.summary) // (Stays with what is under it.)
        row.kind = md::RowKind::Heading;
    else if (fold == folding::FoldKind::Table || fold == folding::FoldKind::Figure
             || fold == folding::FoldKind::Equation)
        row.kind = md::RowKind::Unbreakable;
    else
        row.kind = md::RowKind::Normal;
    // Any line may end a column (not only after two of a paragraph).
    if (!m_options.avoidSingleLines && row.kind == md::RowKind::Normal && b.kind() == RenderedBlock::Kind::Rich)
        row.cuts = row.tops.mid(1);
    findRefs(row);
    Q_UNUSED(index);
}

void MarkdownSource::renderFigure(Row &row, RenderContext ctx, const core::Block &block)
{
    const int index = int(&row - m_rows.data());
    Item &item = m_items[row.item];
    const ItemChoices c = choicesFor(row.item);
    const qreal column = ctx.width;
    RenderContext fig = ctx;
    switch (c.width) {
    case FigureWidth::Automatic:
        // As the user sized it in the Visual view, else fitted to the line.
        fig.figureScales = m_figures.scalesAt(m_options.figureScales, figures::find(row.block),
                                              {row.blockIndex, row.blockOffset});
        break;
    case FigureWidth::Percent:
        fig.width = qMax<qreal>(1, std::floor(column * c.widthPercent / 100));
        fig.figureFill = true;
        break;
    case FigureWidth::Full:
        fig.figureFill = true;
        break;
    }
    if (c.colours == DiagramColours::Visual) {
        fig.mermaidTheme = Settings::instance().text(key::mermaidTheme);
        fig.diagramsOnPaper = false;
    }
    row.rendered = RenderedBlock::create(block, sourceOf(row), fig);
    ++m_renderCount;
    const RenderedBlock &b = *row.rendered;
    row.pending = b.isPending();
    if (remakeable(b))
        row.madeIn = std::make_shared<const RenderContext>(fig);
    row.paintWidth = fig.width;
    row.scale = 1;
    QRectF box;
    for (const RenderedBlock::Figure &f : b.figures())
        box = box.isNull() ? f.rect : box.united(f.rect);
    if (box.isEmpty()) // (Missing, or a diagram still being drawn: the block.)
        box = QRectF(0, 0, fig.width, b.height());
    const qreal fw = box.width();

    // The caption: its label in bold, then its text, in the caption size.
    const QString text = c.caption ? c.caption->trimmed() : m_options.captions ? item.documentCaption : QString();
    item.caption = text;
    QString html;
    if (item.number > 0)
        html = QStringLiteral("<b>%1</b>").arg(tr("Figure %1.").arg(item.number).toHtmlEscaped());
    if (!text.isEmpty())
        html += (html.isEmpty() ? QString() : QStringLiteral(" ")) + text.toHtmlEscaped();

    // Text beside it: on the right if narrow (and asked), in one column only.
    bool wrap = false;
    bool left = false;
    if (m_options.columns == 1 && c.where == FigurePlace::InText) {
        if (c.around == TextAround::WrapRight)
            wrap = true;
        else if (c.around == TextAround::WrapLeft)
            wrap = left = true;
        else if (c.around == TextAround::Automatic)
            wrap = m_options.wrapNarrow && !row.pending && fw < column * narrowShare;
    }
    const qreal captionWidth = qMin(column, wrap ? qMax(fw, column * 0.2) : qMax(fw, column * 0.25));
    std::shared_ptr<RenderedBlock> caption;
    if (!html.isEmpty()) {
        row.captionHtml = QStringLiteral("<p>%1</p>").arg(html);
        row.captionWidth = captionWidth;
        row.captionIn = m_madeContext; // (ctx: the rows' context.)
        caption = renderCaption(row.captionHtml, ctx, captionWidth);
    }
    const qreal boxWidth = caption ? qMax(fw, captionWidth) : fw;
    ItemAlign align = c.align;
    if (align == ItemAlign::Automatic)
        align = item.kind == Item::Kind::Diagram ? ItemAlign::Centre : ItemAlign::Left;
    if (wrap)
        align = left ? ItemAlign::Left : ItemAlign::Right;
    qreal figLeft = 0;
    qreal captionX = 0;
    switch (align) {
    case ItemAlign::Automatic:
    case ItemAlign::Left:
        figLeft = 0;
        captionX = 0;
        break;
    case ItemAlign::Centre:
        figLeft = (column - fw) / 2;
        captionX = (column - captionWidth) / 2;
        break;
    case ItemAlign::Right:
        figLeft = column - fw;
        captionX = column - (wrap ? boxWidth : captionWidth);
        break;
    }
    row.align = align;
    item.around = wrap ? (left ? TextAround::WrapLeft : TextAround::WrapRight) : TextAround::None;
    item.automaticAround = m_options.columns == 1 && c.where == FigurePlace::InText && m_options.wrapNarrow && !row.pending
                                   && fw < column * narrowShare
                               ? TextAround::WrapRight
                               : TextAround::None;
    item.align = align;
    item.automaticAlign = item.kind == Item::Kind::Diagram ? ItemAlign::Centre : ItemAlign::Left;
    item.widthPercent = qBound(1, qRound(100 * fw / column), 100);
    row.figureLeft = figLeft;
    row.figureWidth = fw;
    row.x = figLeft - box.left();
    const int blockHeight = qCeil(b.height());
    if (caption) {
        const int gap = qRound(proportionBase(ctx.font) * ctx.lineHeight * 0.3);
        row.figureBottom = qCeil(box.bottom());
        row.captionTop = row.figureBottom + gap;
        row.caption = caption;
        row.captionX = qBound<qreal>(0, captionX, qMax<qreal>(0, column - captionWidth));
        // (As much room under it as under the picture before.)
        row.height = row.captionTop + qCeil(caption->height()) + qMax(0, (blockHeight - row.figureBottom) / 2);
    } else {
        row.height = blockHeight;
        row.figureBottom = blockHeight;
    }
    row.fullHeight = row.height;
    row.tops = {0};
    row.cuts.clear();
    row.headerTop = row.headerHeight = 0;
    // (A picture missing, or a diagram not drawn yet, is not one.)
    row.kind = b.firstPicture() ? md::RowKind::Picture : md::RowKind::Unbreakable;
    switch (c.where) {
    case FigurePlace::InText:
        row.place = md::Place::InText;
        break;
    case FigurePlace::Top:
        row.place = md::Place::Top;
        break;
    case FigurePlace::Bottom:
        row.place = md::Place::Bottom;
        break;
    case FigurePlace::OwnPage:
        row.detached = true;
        break;
    }
    // A numbered figure may move away (the paragraph before it says where
    // it went); one placed at the top or bottom moves to get there.
    row.floats = !wrap && (row.place != md::Place::InText || item.number > 0);
    row.shrinks = !wrap && row.place == md::Place::InText;

    const QString size = fw >= column - 0.5 ? tr("full") : QStringLiteral("%1%").arg(qRound(100 * fw / column));
    QString where;
    if (wrap)
        where = left ? tr("wrap left") : tr("wrap");
    else if (c.where == FigurePlace::OwnPage)
        where = tr("own page");
    else if (c.where == FigurePlace::Top)
        where = tr("top");
    else if (c.where == FigurePlace::Bottom)
        where = tr("bottom");
    else
        where = align == ItemAlign::Centre ? tr("centred") : align == ItemAlign::Right ? tr("right") : tr("left");
    item.summary = where + QStringLiteral(" · ") + size;
    // Others of its paragraph, in it as text has them: under its choices.
    const std::vector<RenderedBlock::Figure> shown = b.figures();
    for (int i = row.item + 1; i < m_items.size() && m_items.at(i).part > 0 && m_itemRows[size_t(i)] == index; ++i) {
        Item &other = m_items[i];
        other.summary = tr("with %1").arg(item.name);
        other.align = align;
        if (size_t(other.part) < shown.size())
            other.widthPercent = qBound(1, qRound(100 * shown[size_t(other.part)].rect.width() / column), 100);
    }
    if (wrap) {
        const qreal gap = wrapGap * m_scale;
        const qreal textWidth = column - boxWidth - gap;
        if (textWidth > column * 0.25) {
            wrapText(index, ctx, textWidth, left ? boxWidth + gap : 0, row.height);
        } else {
            item.summary = where + QStringLiteral(" · ") + size;
        }
    }
}

// The rows after a wrapped figure, beside it at `textWidth` (from x in the
// column) while they start above its bottom: whole, or a paragraph that
// goes on below it begun beside it and ended at the column's width.
void MarkdownSource::wrapText(int index, const RenderContext &ctx, qreal textWidth, qreal x, int boxHeight)
{
    Row &owner = m_rows[size_t(index)];
    RenderContext narrow = ctx;
    narrow.width = qMax<qreal>(1, std::floor(textWidth));
    owner.besideX = x;
    bool remake = true; // All the text beside it can be made again
    int y = 0;
    const int n = int(m_rows.size());
    for (int j = index + 1; j < n && y < boxHeight; ++j) {
        Row &r = m_rows[size_t(j)];
        if (r.joinedTo >= 0) // (In its group, above.)
            continue;
        if (r.gap) {
            // (The blank between it and the text: the text starts at its top.)
            const int h = owner.beside.empty() ? 0 : r.height;
            owner.beside.push_back({j, nullptr, y, h});
            y += h;
            r.wrapOwner = index;
            r.height = 0;
            continue;
        }
        const std::string_view html(r.block.html.data(), r.block.html.size());
        const bool text = r.block.kind == core::BlockKind::Html && r.item < 0 && r.group < 0 && !r.noteDefinition && !r.topHeading
                          && !r.rule && r.equation == 0 && !html.starts_with("<table") && !r.synthetic;
        if (!text)
            break;
        const core::Block block = preparedBlock(r, &r.added);
        std::shared_ptr<RenderedBlock> beside = RenderedBlock::create(block, sourceOf(r), narrow);
        ++m_renderCount;
        if (beside->kind() != RenderedBlock::Kind::Rich)
            break;
        r.wrapOwner = index;
        r.stale = false;
        // Waiting as its text beside the figure is (and its tail, below).
        r.pending = beside->isPending();
        remake = remake && remakeable(*beside);
        // (Beside it, its text is the figure's, let go and made again with it.)
        unlist(j);
        r.madeIn.reset();
        r.rendered.reset();
        r.made = false;
        touchPictures(j);
        const int h = qCeil(beside->height());
        // One paragraph (no list, quote or table in it) can go on below.
        const bool paragraph = html.starts_with("<p") && std::string_view(html).find("<p", 2) == std::string_view::npos;
        if (y + h > boxHeight && paragraph) {
            const std::optional<int> at = beside->lineStartBelow(boxHeight - y);
            const std::optional<QRectF> line = at ? beside->caretRect(*at) : std::nullopt;
            std::unique_ptr<RenderedBlock> tail =
                at && *at > 0 && line ? RenderedBlock::createFrom(block, sourceOf(r), ctx, *at) : nullptr;
            if (tail) {
                const int head = qFloor(line->top());
                owner.beside.push_back({j, beside, y, head});
                y += head;
                ++m_renderCount;
                r.tail = true;
                r.tailFrom = *at;
                r.rendered = std::move(tail);
                r.made = true;
                r.pending = r.pending || r.rendered->isPending();
                if (remakeable(*r.rendered))
                    r.madeIn = m_madeContext; // (ctx: the rows' context.)
                r.scale = 1;
                r.height = qCeil(r.rendered->height());
                takeBreaks(r.tops, r.cuts, *r.rendered, 1, 0);
                if (!m_options.avoidSingleLines)
                    r.cuts = r.tops.mid(1);
                r.kind = md::RowKind::Normal;
                r.headerTop = r.headerHeight = 0;
                findRefs(r);
                touchPictures(j);
                if (r.madeIn)
                    list(j);
                break;
            }
        }
        owner.beside.push_back({j, beside, y, h});
        y += h;
        r.kind = md::RowKind::Gap;
        r.height = 0;
        r.tops = {0};
        r.cuts.clear();
        r.refs.clear();
    }
    if (remake)
        owner.besideIn = std::make_shared<const RenderContext>(narrow);
    // Blank lines after the text beside it are the figure's room.
    while (!owner.beside.empty() && !owner.beside.back().block) {
        Row &r = m_rows[size_t(owner.beside.back().row)];
        y -= owner.beside.back().height;
        r.wrapOwner = -1;
        r.height = spaceOf(r);
        owner.beside.pop_back();
    }
    if (!owner.beside.empty()) {
        // In one piece with its text: it does not move away from it.
        owner.height = qMax(owner.height, y);
        owner.kind = md::RowKind::Unbreakable;
        owner.floats = owner.shrinks = false;
    }
}

namespace {

// "a" to "z", then "aa", "ab", ...
QString letterOf(int index)
{
    QString text;
    for (++index; index > 0; index = (index - 1) / 26)
        text.prepend(QChar(u'a' + (index - 1) % 26));
    return text;
}

qreal alignShare(ItemAlign align)
{
    return align == ItemAlign::Centre ? 0.5 : align == ItemAlign::Right ? 1 : 0;
}

} // namespace

// The rows of a group's pictures, with the text under each. `sketch`: only
// where the pictures go, the text as high as it is now.
MarkdownSource::GroupLayout MarkdownSource::layOutGroup(int index, const RenderContext &ctx, bool sketch) const
{
    const Group &group = m_groups.at(index);
    const ItemChoices c = groupChoicesFor(index);
    const QList<int> shown = shownIn(index);
    const bool letters = c.letters && shown.size() > 1;
    GroupLayout out;
    out.width = c.width == FigureWidth::Percent ? qMax<qreal>(1, std::floor(ctx.width * c.widthPercent / 100)) : ctx.width;
    out.align = c.align == ItemAlign::Automatic ? ItemAlign::Left : c.align;
    out.x = (ctx.width - out.width) * alignShare(out.align);
    const qreal line = proportionBase(ctx.font) * ctx.lineHeight;
    const qreal textGap = qRound(line * 0.3);

    QByteArray html;
    for (qsizetype i = 0; i < shown.size(); ++i) {
        const int item = shown.at(i);
        html += "<p>" + m_groupTags[size_t(index)].at(group.pictures.indexOf(item)) + "</p>";
        const ItemChoices own = choicesFor(item);
        const QString text = own.caption ? own.caption->trimmed() : m_options.captions ? m_items.at(item).documentCaption : QString();
        Row::Cell cell;
        cell.item = item;
        if (letters)
            cell.html = QStringLiteral("<b>(%1)</b>").arg(letterOf(int(i)));
        if (!text.isEmpty())
            cell.html += (cell.html.isEmpty() ? QString() : QStringLiteral(" ")) + text.toHtmlEscaped();
        if (!cell.html.isEmpty())
            cell.html = QStringLiteral("<p>%1</p>").arg(cell.html);
        out.cells.push_back(std::move(cell));
    }
    out.block = htmlBlock(QString::fromUtf8(html));
    std::vector<QSizeF> sizes = RenderedBlock::pictureSizes(out.block, ctx);
    sizes.resize(out.cells.size());

    // The group's own caption, under all of them.
    const QString text = c.caption ? c.caption->trimmed() : QString();
    if (group.number > 0)
        out.captionHtml = QStringLiteral("<b>%1</b>").arg(tr("Figure %1.").arg(group.number).toHtmlEscaped());
    if (!text.isEmpty())
        out.captionHtml += (out.captionHtml.isEmpty() ? QString() : QStringLiteral(" ")) + text.toHtmlEscaped();
    qreal under = 0;
    if (!out.captionHtml.isEmpty()) {
        out.captionHtml = QStringLiteral("<p>%1</p>").arg(out.captionHtml);
        if (!sketch)
            out.caption = renderCaption(out.captionHtml, ctx, out.width);
        under = 2 * textGap + (out.caption ? out.caption->height() : line);
    }

    together::PaperOptions o;
    o.width = out.width;
    o.perRow = c.perRow;
    o.sameHeight = c.sameHeight;
    o.gap = groupGaps[int(c.space)] * m_scale;
    o.captionGap = qRound(line * 0.4);
    o.align = alignShare(out.align);
    o.enlarge = c.width != FigureWidth::Automatic;
    o.least = m_scale * (c.together.value_or(m_options.picturesTogether) == PicturesOnPaper::LargeEnough ? largeEnough : leastBeside);
    o.mostHeight = qMax<qreal>(line, ctx.figureHeight - qMin(under, ctx.figureHeight / 2));
    for (const int item : shown) {
        const ItemChoices own = choicesFor(item);
        o.shares.push_back(own.width == FigureWidth::Full      ? 1
                           : own.width == FigureWidth::Percent ? qMin(0.99, own.widthPercent / 100.0)
                                                               : 0);
    }
    std::map<std::pair<int, int>, std::shared_ptr<RenderedBlock>> made; // By picture and width
    const auto textFor = [&](int i, qreal width) {
        std::shared_ptr<RenderedBlock> &block = made[{i, qRound(width)}];
        if (!block)
            block = renderCaption(out.cells[size_t(i)].html, ctx, qRound(width));
        return block;
    };
    const Row *row = nullptr; // (As laid out now.)
    if (sketch && !group.shown.isEmpty())
        row = &m_rows[size_t(m_itemRows[size_t(group.shown.constFirst())])];
    o.captionHeight = [&](int i, qreal width) -> qreal {
        const Row::Cell &cell = out.cells[size_t(i)];
        if (cell.html.isEmpty())
            return 0;
        if (!sketch)
            return textGap + textFor(i, width)->height();
        for (size_t k = 0; row && k < row->cells.size(); ++k) {
            if (row->cells[k].item == cell.item && !row->cells[k].room.isEmpty())
                return textGap + row->cells[k].room.height();
        }
        return textGap + line;
    };
    out.places = together::layOutOnPaper(sizes, o);
    for (size_t i = 0; i < out.cells.size(); ++i) {
        Row::Cell &cell = out.cells[i];
        const together::Cell &place = out.places.cells[i];
        cell.picture = place.picture;
        if (place.caption.isEmpty())
            continue;
        cell.room = place.caption.adjusted(0, textGap, 0, 0);
        if (!sketch)
            cell.text = textFor(int(i), place.caption.width());
    }
    return out;
}

void MarkdownSource::renderGroup(Row &row, const RenderContext &ctx)
{
    Group &group = m_groups[row.group];
    const ItemChoices c = groupChoicesFor(row.group);
    group.shown = shownIn(row.group);
    GroupLayout layout = layOutGroup(row.group, ctx, false);
    RenderContext in = ctx;
    in.width = layout.width;
    in.together.emplace();
    in.together->places = std::make_shared<const together::Layout>(layout.places);
    in.together->columnWidth = ctx.width;
    row.block = layout.block;
    row.rendered = RenderedBlock::create(row.block, sourceOf(row), in);
    ++m_renderCount;
    row.pending = row.rendered->isPending();
    if (remakeable(*row.rendered))
        row.madeIn = std::make_shared<const RenderContext>(in);
    row.captionIn = m_madeContext; // (ctx: the rows' context.)
    row.x = layout.x;
    row.paintWidth = layout.width;
    row.scale = 1;
    row.align = layout.align;
    row.figureLeft = layout.x;
    row.figureWidth = layout.width;
    row.cells = std::move(layout.cells);
    row.tops = {0};
    row.cuts.clear();
    int most = 0;
    for (size_t r = 0; r < layout.places.rows.size(); ++r) {
        const together::Row &band = layout.places.rows[r];
        row.bands.push_back({qFloor(band.top), qCeil(band.bottom)});
        if (r > 0) {
            row.tops.append(qFloor(band.top));
            row.cuts.append(qFloor(band.top));
        }
        most = qMax(most, band.last - band.first + 1);
        qreal room = layout.width - (band.last - band.first) * groupGaps[int(c.space)] * m_scale;
        for (int i = band.first; i <= band.last; ++i) {
            row.cells[size_t(i)].row = int(r);
            row.cells[size_t(i)].letter = c.letters && row.cells.size() > 1 ? letterOf(i) : QString();
            Item &item = m_items[row.cells[size_t(i)].item];
            const ItemChoices own = choicesFor(row.cells[size_t(i)].item);
            item.caption = own.caption ? own.caption->trimmed() : m_options.captions ? item.documentCaption : QString();
            item.align = layout.align;
            item.widthPercent = qBound(1, qRound(100 * row.cells[size_t(i)].picture.width() / qMax<qreal>(1, room)), 100);
            item.summary = tr("row %1").arg(r + 1);
        }
    }
    // (As much room under it as under a picture alone.)
    const qreal below = row.rendered->height() - layout.places.height;
    if (layout.caption) {
        row.captionHtml = layout.captionHtml;
        row.captionWidth = layout.width;
        row.caption = std::move(layout.caption);
        row.captionX = layout.x;
        row.figureBottom = qCeil(layout.places.height);
        row.captionTop = row.figureBottom + 2 * qRound(proportionBase(ctx.font) * ctx.lineHeight * 0.3);
        row.height = row.captionTop + qCeil(row.caption->height() + below / 2);
    } else {
        row.height = qCeil(layout.places.height + below);
    }
    row.fullHeight = row.height;
    group.caption = c.caption ? c.caption->trimmed() : QString();
    group.mostPerRow = most;
    group.widthPercent = qRound(100 * layout.width / qMax<qreal>(1, ctx.width));
    group.width = layout.width / m_scale;
    group.align = layout.align;
    tellCells(row);
    // Numbered, or placed at the top or bottom, it moves whole, as a picture
    // does, the text after it filling the room; else a page (or column) that
    // has no room for all of it ends after one of its rows. So does one
    // higher than a page.
    row.detached = c.where == FigurePlace::OwnPage;
    const bool whole = row.height <= m_columnHeight && (group.number > 0 || c.where != FigurePlace::InText);
    row.kind = whole ? md::RowKind::Picture : md::RowKind::Normal;
    row.place = !whole                          ? md::Place::InText
                : c.where == FigurePlace::Top    ? md::Place::Top
                : c.where == FigurePlace::Bottom ? md::Place::Bottom
                                                 : md::Place::InText;
    row.floats = whole;
    row.shrinks = false;
    row.headerTop = row.headerHeight = 0;
}

void MarkdownSource::renderTable(Row &row, RenderContext ctx, const core::Block &block)
{
    Item &item = m_items[row.item];
    const ItemChoices c = choicesFor(row.item);
    const qreal column = ctx.width;
    RenderContext t = ctx;
    t.overflow = true;
    t.tableOneLine = true;
    t.tableEqualColumns = c.columnWidths == ColumnWidths::Equal;
    RenderContext made = t; // What it is last rendered in
    row.rendered = RenderedBlock::create(block, sourceOf(row), t);
    ++m_renderCount;
    const RenderedBlock *b = row.rendered.get();
    qreal natural = qMax<qreal>(1, b->contentWidth());
    const TextSizes sizes = m_options.sizes.resolved();
    const qreal points = sizes.table > 0 ? sizes.table : sizes.body;
    const qreal smallest = c.smallestText > 0 ? c.smallestText : sizes.smallestTable;
    const qreal least = qMin<qreal>(1, smallest / points);
    // Room in the side margins: down to the limit from the paper's edge,
    // never inside what the printer can print.
    qreal leftRoom = 0;
    qreal rightRoom = 0;
    if (m_options.columns == 1 && c.growIntoMargins && !m_options.paper.isEmpty()) {
        const qreal limit = c.marginLimit * 72 / 25.4;
        leftRoom = qMax<qreal>(0, m_options.margins.left() - qMax(limit, m_options.printerMargins.left())) * m_scale;
        rightRoom = qMax<qreal>(0, m_options.margins.right() - qMax(limit, m_options.printerMargins.right())) * m_scale;
    }
    // Automatic, it is centred on the page once it grows into the margins
    // (or is drawn smaller to fit them).
    const bool grows = natural > column + 0.5
                       && (c.fit == TableFit::Shrink
                           || (c.fit == TableFit::Automatic && natural * least <= column + leftRoom + rightRoom + 0.5));
    item.automaticAlign = grows ? ItemAlign::Centre : ItemAlign::Left;
    ItemAlign align = c.align;
    if (align == ItemAlign::Left)
        leftRoom = 0; // (It grows to the right only.)
    const qreal wide = column + leftRoom + rightRoom;
    const qreal sideWidth = m_sidewaysSize.width() * m_scale;
    enum class Mode { Fits, Margins, Shrunk, Sideways, Split } mode = Mode::Fits;
    qreal scale = 1;
    switch (c.fit) {
    case TableFit::Automatic:
        if (natural <= column + 0.5) {
            mode = Mode::Fits;
        } else if (natural <= wide + 0.5) {
            mode = Mode::Margins;
        } else if (natural * least <= wide + 0.5) {
            mode = Mode::Shrunk;
            scale = wide / natural;
        } else if (natural * least <= sideWidth + 0.5) {
            mode = Mode::Sideways;
            scale = qMin<qreal>(1, sideWidth / natural);
        } else {
            mode = Mode::Split;
            scale = least;
        }
        break;
    case TableFit::Shrink:
        scale = qMin<qreal>(1, wide / natural);
        mode = natural <= column + 0.5 ? Mode::Fits : scale < 1 ? Mode::Shrunk : Mode::Margins;
        break;
    case TableFit::Sideways:
        mode = Mode::Sideways;
        scale = qMin<qreal>(1, sideWidth / natural);
        break;
    case TableFit::Split:
        mode = natural <= column + 0.5 ? Mode::Fits : Mode::Split;
        break;
    }
    // Its columns over pages, the first on each: as many as fit after it.
    const qreal sliceWidth = c.fit == TableFit::Split ? column : sideWidth;
    if (mode == Mode::Split) {
        const RenderedBlock::TableGrid *grid = b->tableGrid();
        // The first column and the widest other one, which a page must hold.
        const auto needs = [](const RenderedBlock::TableGrid &g) {
            const auto &xs = g.xs;
            qreal widest = 0;
            for (size_t col = 1; col + 1 < xs.size(); ++col)
                widest = qMax(widest, xs[col + 1] - xs[col]);
            return std::pair<qreal, qreal>(xs[1] - xs[0], widest);
        };
        if (grid && grid->cols() > 1) {
            // Too wide for that: narrower columns, their text wrapped (the
            // first at most two fifths of the page if it is the wider).
            const qreal room = std::floor(sliceWidth / scale) - 1;
            if (const auto [firstWidth, widest] = needs(*grid); firstWidth + widest > room) {
                RenderContext narrower = t;
                narrower.tableFirstColumnMost = firstWidth > room * 0.4 ? std::floor(room * 0.4) : 0;
                narrower.tableColumnMost = room - qMin(firstWidth, narrower.tableFirstColumnMost > 0
                                                                       ? narrower.tableFirstColumnMost
                                                                       : firstWidth);
                row.rendered = RenderedBlock::create(block, sourceOf(row), narrower);
                made = narrower;
                ++m_renderCount;
                b = row.rendered.get();
                natural = qMax<qreal>(1, b->contentWidth());
                grid = b->tableGrid();
            }
        }
        if (grid && grid->cols() > 1) {
            // What still does not fit (a picture, a formula): smaller.
            if (const auto [firstWidth, widest] = needs(*grid); (firstWidth + widest) * scale > sliceWidth)
                scale = sliceWidth / (firstWidth + widest);
            const auto &xs = grid->xs;
            const qreal first = (xs[1] - xs[0]) * scale;
            int a = 1;
            while (a < grid->cols()) {
                int e = a + 1;
                while (e < grid->cols() && first + (xs[size_t(e) + 1] - xs[size_t(a)]) * scale <= sliceWidth)
                    ++e;
                row.slices.push_back({a, e});
                a = e;
            }
        } else {
            mode = Mode::Sideways;
            scale = qMin<qreal>(1, sideWidth / natural);
        }
    }
    const bool centred = align == ItemAlign::Centre
                         || (align == ItemAlign::Automatic && (mode == Mode::Margins || mode == Mode::Shrunk));
    item.align = centred ? ItemAlign::Centre : ItemAlign::Left;
    row.pending = b->isPending();
    if (remakeable(*b))
        row.madeIn = std::make_shared<const RenderContext>(made);
    const qreal drawn = natural * scale;
    if (mode == Mode::Sideways || mode == Mode::Split) {
        row.detached = true;
        row.sideways = mode == Mode::Sideways || c.fit != TableFit::Split;
        row.detachedScale = scale;
        row.x = 0;
    } else if (centred) {
        row.x = mode == Mode::Fits ? (column - drawn) / 2 : -leftRoom + (wide - drawn) / 2;
    } else {
        row.x = 0;
    }
    row.scale = scale;
    row.figureLeft = row.x;
    row.figureWidth = drawn;

    // The caption over it, in the middle.
    const QString text = c.caption ? c.caption->trimmed() : QString();
    item.caption = text;
    QString html;
    if (item.number > 0)
        html = QStringLiteral("<b>%1</b>").arg(tr("Table %1.").arg(item.number).toHtmlEscaped());
    if (!text.isEmpty())
        html += (html.isEmpty() ? QString() : QStringLiteral(" ")) + text.toHtmlEscaped();
    const qreal captionWidth = row.detached ? qMin(drawn, row.sideways ? sideWidth : column) : qMax(qMin(drawn, wide), column * 0.5);
    if (!html.isEmpty()) {
        row.captionHtml = QStringLiteral("<p align=\"center\">%1</p>").arg(html);
        row.captionWidth = captionWidth;
        row.captionIn = m_madeContext; // (ctx: the rows' context.)
        row.caption = renderCaption(row.captionHtml, ctx, captionWidth);
        row.captionX = row.detached ? 0 : row.x + (drawn - captionWidth) / 2;
        row.captionTop = 0;
        row.blockTop = qCeil(row.caption->height());
    }
    row.height = row.blockTop + qCeil(b->height() * scale);
    row.fullHeight = row.height;
    takeBreaks(row.tops, row.cuts, *b, scale, row.blockTop);
    const RenderedBlock::Breaks &breaks = b->breaks();
    row.headerTop = row.blockTop + qRound(breaks.headerTop * scale);
    row.headerHeight = breaks.table && c.repeatHeader ? qCeil(breaks.headerHeight * scale) : 0;
    row.kind = breaks.table ? md::RowKind::Table : md::RowKind::Unbreakable;

    const QString size = QStringLiteral("%1 pt").arg(QLocale().toString(points * scale, 'f', 1));
    switch (mode) {
    case Mode::Fits:
        item.summary = tr("fits");
        break;
    case Mode::Margins:
        item.summary = tr("margins");
        break;
    case Mode::Shrunk:
        item.summary = leftRoom + rightRoom > 0 ? size + QStringLiteral(" · ") + tr("margins") : size;
        break;
    case Mode::Sideways:
        item.summary = scale < 1 ? tr("own sideways page") + QStringLiteral(" · ") + size : tr("own sideways page");
        break;
    case Mode::Split:
        item.summary = tr("split over %n pages", nullptr, int(row.slices.size())) + (scale < 1 ? QStringLiteral(" · ") + size : QString());
        break;
    }
}

// Where the notes first referred to from the row are, in it: the links to
// them in its text (and the text beside it).
void MarkdownSource::findRefs(Row &row)
{
    row.refs.clear();
    if (!m_options.footnotesAtPageBottom || m_notes.empty())
        return;
    const int index = int(&row - m_rows.data());
    // The links to the notes first referred to from `firstRow` in block b
    // (above `below`, from its top), drawn `scale` times as large from `top`;
    // with `rest`, those not found in it at the top.
    const auto add = [&](const RenderedBlock *b, int firstRow, qreal scale, int top, qreal below, bool rest) {
        QSet<int> found;
        if (b) {
            for (const auto &[href, y] : b->anchorTops(QStringLiteral("#fn-"))) {
                const int note = m_noteIndex.value(href.mid(4), -1);
                if (note < 0 || m_notes[size_t(note)].firstRow != firstRow || found.contains(note))
                    continue;
                found.insert(note);
                if (y * scale < below)
                    row.refs.append({top + qFloor(y * scale), note});
            }
        }
        if (!rest)
            return;
        for (const QString &name : m_rows[size_t(firstRow)].refNames) {
            const int note = m_noteIndex.value(name, -1);
            if (note >= 0 && m_notes[size_t(note)].firstRow == firstRow && !found.contains(note)) {
                found.insert(note);
                row.refs.append({top, note});
            }
        }
    };
    if (row.detached && row.rendered) // (Where it is on its own pages.)
        add(row.rendered.get(), index, row.detachedScale, row.blockTop, 1e9, true);
    else if (row.kind != md::RowKind::Gap && row.rendered)
        add(row.rendered.get(), index, row.scale, row.blockTop, 1e9, true);
    for (const Row::Beside &b : row.beside) {
        if (b.block)
            add(b.block.get(), b.row, 1, b.top, b.height, !m_rows[size_t(b.row)].tail);
    }
}

qreal MarkdownSource::equationRoom() const
{
    // Up to three digits, and a space before.
    const QFontMetricsF metrics(m_context->font);
    return metrics.horizontalAdvance(QStringLiteral(" (999)"));
}

QString MarkdownSource::sourceOf(const Row &row) const
{
    return sourceOfLines(row.firstLine, row.lastLine);
}

QString MarkdownSource::sourceOfLines(int first, int last) const
{
    const int from = m_lineStarts[size_t(first)];
    const int to = size_t(last + 1) < m_lineStarts.size() ? m_lineStarts[size_t(last + 1)] - 1 : int(m_text.size());
    QString source = m_text.mid(from, to - from);
    source.remove(u'\r');
    return source;
}

// The groups of the document's pictures. A line of badges is none, nor are
// pictures none of which is there (each shows as a mark, as alone); found by
// their sizes, for which their files' first bytes are enough. And only of
// pictures that will all be items: parse() goes by the same.
std::vector<figures::PictureGroup> MarkdownSource::groupsIn(std::span<const core::Block> blocks)
{
    m_groupsWait = false;
    m_groupTags.clear();
    std::vector<figures::PictureGroup> groups;
    if (m_options.diagram != folding::DiagramLanguage::None)
        return groups;
    qreal scale = 1;
    RenderContext ctx = context(m_options, 600, 1000, &scale);
    ctx.requestRemoteImages = false; // (Asked for when their rows are rendered.)
    ctx.keptDownloads = m_downloads;
    const qreal line = proportionBase(ctx.font) * ctx.lineHeight;
    const auto isItem = [&](int index) {
        const core::Block &block = blocks[size_t(index)];
        const int first = int(block.first_line);
        const int last = int(block.last_line);
        return first >= 0 && first <= last && last < int(m_lineStarts.size())
               && (index == 0 || first > int(blocks[size_t(index - 1)].last_line))
               && RenderedBlock::mayHaveFigure(sourceOfLines(first, last))
               && folding::classify(block).kind == folding::FoldKind::Figure;
    };
    for (const figures::PictureGroup &group : figures::pictureGroups(blocks)) {
        if (!std::all_of(group.pictures.cbegin(), group.pictures.cend(),
                         [&, checked = -1](const figures::GroupPicture &picture) mutable {
                             return checked == picture.block || isItem(checked = picture.block);
                         }))
            continue;
        QByteArray html;
        QList<QByteArray> tags;
        for (const figures::GroupPicture &picture : group.pictures) {
            const rust::String &from = blocks[size_t(picture.block)].html;
            tags.append(QByteArray(from.data() + picture.offset, picture.length));
            html += "<p>" + tags.constLast() + "</p>";
        }
        if (m_options.groupsOfAnySize) {
            groups.push_back(group);
            m_groupTags.push_back(std::move(tags));
            continue;
        }
        const std::vector<QSizeF> sizes = RenderedBlock::pictureSizes(htmlBlock(QString::fromUtf8(html)), ctx);
        const auto unknown = [](const QSizeF &size) { return size.isEmpty(); };
        m_groupsWait = m_groupsWait || (m_options.remoteImages && std::any_of(sizes.begin(), sizes.end(), unknown));
        if (sizes.size() != size_t(group.pictures.size())
            || std::all_of(sizes.begin(), sizes.end(), [line](const QSizeF &size) { return size.height() < 2 * line; }))
            continue;
        groups.push_back(group);
        m_groupTags.push_back(std::move(tags));
    }
    return groups;
}

// The rows of pictures that print side by side made one, that of the first
// of them; the others' rows are nothing. A picture taken out of the group
// has its own: before it, if it comes before all others in the document,
// else after it.
void MarkdownSource::joinGroupRows()
{
    if (std::none_of(m_groups.cbegin(), m_groups.cend(), [](const Group &group) { return group.sideBySide; }))
        return;
    std::vector<Row> rows;
    rows.reserve(m_rows.size() + 16);
    std::vector<int> moved(m_rows.size()); // The new row of each
    std::vector<int> itemRows = m_itemRows;
    std::vector<int> owners(size_t(m_groups.size()), -1);
    int item = 0; // The first of the next row that has one
    for (size_t r = 0; r < m_rows.size(); ++r) {
        moved[r] = int(rows.size());
        if (m_rows[r].item < 0) {
            rows.push_back(std::move(m_rows[r]));
            continue;
        }
        item = m_rows[r].item;
        int end = item + 1;
        while (end < m_items.size() && m_itemRows[size_t(end)] == int(r))
            ++end;
        const int g = m_items.at(item).group;
        if (g < 0 || !m_groups.at(g).sideBySide) {
            for (int i = item; i < end; ++i)
                itemRows[size_t(i)] = int(rows.size());
            rows.push_back(std::move(m_rows[r]));
            continue;
        }
        const Row whole = m_rows[r];
        const auto push = [&](Row row, bool prints) {
            if (int(rows.size()) > moved[r] && prints) {
                // Another of the same paragraph: the space between blocks.
                Row gap;
                gap.firstLine = gap.lastLine = whole.lastLine;
                gap.gap = gap.spacing = true;
                gap.stale = false;
                gap.kind = md::RowKind::Gap;
                gap.tops = {0};
                rows.push_back(std::move(gap));
            } else if (!prints) {
                // (Nothing shows here: no space before it.)
                for (auto gap = rows.rbegin(); int(rows.size()) == moved[r] && gap != rows.rend() && gap->gap; ++gap)
                    gap->spacing = false;
            }
            row.addresses = row.tasks = false;
            rows.push_back(std::move(row));
        };
        bool joined = false;
        for (int i = item; i < end; ++i) {
            if (!m_groups.at(g).shown.contains(i)) {
                Row alone = whole;
                alone.item = i;
                if (end - item > 1) {
                    alone.block = htmlBlock(QStringLiteral("<p>%1</p>").arg(QString::fromUtf8(
                        m_groupTags[size_t(g)].at(m_groups.at(g).pictures.indexOf(i)))));
                    const std::string_view html(whole.block.html.data(), whole.block.html.size());
                    const QList<figures::Found> found = figures::findInHtml(html, true);
                    alone.blockOffset = found.value(m_items.at(i).part).offset;
                }
                push(std::move(alone), true);
                itemRows[size_t(i)] = int(rows.size()) - 1;
                continue;
            }
            if (owners[size_t(g)] < 0) {
                Row owner = whole;
                owner.item = -1;
                owner.group = g;
                push(std::move(owner), true);
                owners[size_t(g)] = int(rows.size()) - 1;
                joined = true; // (All of this paragraph's.)
            } else if (!joined) {
                Row other = whole;
                other.item = -1;
                other.joinedTo = owners[size_t(g)];
                push(std::move(other), false);
                joined = true;
            }
            itemRows[size_t(i)] = owners[size_t(g)];
        }
    }
    m_rows = std::move(rows);
    m_itemRows = std::move(itemRows);
    for (int &row : m_lineToRow)
        row = size_t(row) < moved.size() ? moved[size_t(row)] : row;
}

void MarkdownSource::parse()
{
    m_parsed = true;
    m_rows.clear();
    m_holding.clear();
    m_heldBytes = 0;
    // (Rows by index: those kept or pinned would be other rows now.)
    m_keptPages.clear();
    m_keptPageBytes = 0;
    m_pinned.clear();
    m_blocks.clear();
    m_blockCount = 0;
    m_items.clear();
    m_itemRows.clear();
    m_earlierIds.clear();
    m_notes.clear();
    m_noteIndex.clear();
    m_linkNumbers.clear();
    m_lineToRow.assign(m_lineStarts.size(), 0);
    const QByteArray utf8 = m_text.toUtf8();
    core::RenderOptions parsing = MarkdownModel::options();
    if (m_options.frontMatter == FrontMatter::Hide)
        parsing.front_matter = 0;
    else if (m_options.frontMatter == FrontMatter::Table)
        parsing.front_matter = 2;
    parsing.diagram = MarkdownModel::diagramOption(m_options.diagram);
    parsing.algorithm_style = m_options.algorithmStyle;
    const rust::Vec<core::Block> blocks = core::blocks(rust::Str(utf8.constData(), utf8.size()), parsing);
    m_figures = FigureIndex(std::span(blocks.data(), blocks.size()));
    const int lines = int(m_lineStarts.size());
    int equations = 0;
    // A gap row for each blank line, and the space between two blocks on
    // the first after a block shown on paper (its height is set by
    // beginPaginate, from the font).
    bool shown = false;   // A block shown on paper so far
    int carrier = -1;     // The first gap row after it
    const auto gapRow = [&](int line) {
        m_lineToRow[size_t(line)] = int(m_rows.size());
        if (shown && carrier < 0)
            carrier = int(m_rows.size());
        Row row;
        row.firstLine = row.lastLine = line;
        row.gap = true;
        row.stale = false;
        row.kind = md::RowKind::Gap;
        row.tops = {0};
        m_rows.push_back(std::move(row));
    };
    int line = 0;
    int figures = 0;
    int tables = 0;
    QHash<QString, int> addresses; // How many pictures so far show each
    QHash<QString, int> others;    // And of those after the first in a paragraph
    m_groups.clear();
    const std::vector<figures::PictureGroup> together = groupsIn(std::span(blocks.data(), blocks.size()));
    m_groups.resize(qsizetype(together.size()));
    std::unordered_map<size_t, std::pair<int, int>> inGroup; // Block -> its group, and its first picture there
    for (size_t g = 0; g < together.size(); ++g) {
        for (int i = 0; i < together[g].pictures.size(); ++i)
            inGroup.try_emplace(size_t(together[g].pictures.at(i).block), int(g), i);
    }
    m_rows.reserve(blocks.size() * 2);
    // Foldable sections are printed open, whether the source or the user has
    // them closed: paper cannot be opened. The summary stands over its text.
    std::unordered_map<size_t, core::Block> tags;
    std::unordered_set<size_t> summaries;
    for (const folding::DetailsSection &section : folding::detailsSections({blocks.data(), blocks.size()})) {
        if (blocks[section.first].rest.empty())
            summaries.insert(size_t(section.first));
        tags.emplace(section.first, folding::detailsBlock(blocks[section.first], true));
        tags.emplace(section.last, folding::detailsBlock(blocks[section.last], true)); // (Not again if it is one block.)
    }
    for (size_t index = 0; index < blocks.size(); ++index) {
        const auto tag = tags.find(index);
        const core::Block &block = tag != tags.end() ? tag->second : blocks[index];
        const int first = qBound(0, int(block.first_line), lines - 1);
        const int last = qBound(first, int(block.last_line), lines - 1);
        if (first < line)
            continue;
        // Link definitions added after a selection: nothing on paper.
        if (m_addedLine >= 0 && first >= m_addedLine && block.kind == core::BlockKind::Hidden)
            continue;
        while (line < first)
            gapRow(line++);
        if (block.kind != core::BlockKind::Hidden) {
            if (carrier >= 0) {
                m_rows[size_t(carrier)].spacing = true;
            } else if (shown) {
                // Right under the block before: a gap row of no line of its
                // own (on the last line before, as the one before link notes).
                Row gap;
                gap.firstLine = gap.lastLine = first - 1;
                gap.gap = gap.spacing = true;
                gap.stale = false;
                gap.kind = md::RowKind::Gap;
                gap.tops = {0};
                m_rows.push_back(std::move(gap));
            }
            shown = true;
            carrier = -1;
        }
        Row row;
        row.firstLine = first;
        row.lastLine = last;
        row.block = block;
        row.blockIndex = int(index);
        row.summary = summaries.contains(index);
        if (block.kind != core::BlockKind::Hidden) {
            row.figures = m_options.diagram != folding::DiagramLanguage::None || RenderedBlock::mayHaveFigure(sourceOf(row));
            const std::string_view html(block.html.data(), block.html.size());
            // (Only a block that may have a picture or is a table can be an item.)
            const folding::FoldKind fold = row.figures || html.starts_with("<table") ? folding::classify(block).kind
                                                                                    : folding::FoldKind::Other;
            if (block.kind == core::BlockKind::Html) {
                if (html.find("<a ") != std::string_view::npos) {
                    const QString text = QString::fromUtf8(html.data(), qsizetype(html.size()));
                    row.addresses = withLinkAddresses(text) != text;
                }
                row.tasks = html.find("<a class=\"task\"") != std::string_view::npos;
                row.topHeading = html.starts_with("<h1>") || html.starts_with("<h1 ");
                row.heading = html.size() > 2 && html.starts_with("<h") && html[2] >= '1' && html[2] <= '6';
                row.rule = html.starts_with("<hr");
                row.mentionable = fold != folding::FoldKind::Figure
                                  && (html.starts_with("<p") || html.starts_with("<ul") || html.starts_with("<ol")
                                      || html.starts_with("<blockquote"));
            } else if (block.kind == core::BlockKind::Math) {
                row.equation = ++equations;
            }
            // Figures and tables.
            const bool table = fold == folding::FoldKind::Table && block.kind == core::BlockKind::Html
                               && html.starts_with("<table");
            if (fold == folding::FoldKind::Figure || table) {
                Item item;
                QString earlier;
                const QString source = sourceOf(row);
                const QString hash = sourceHash(source);
                item.firstLine = first;
                item.lastLine = last;
                const QString text = QString::fromUtf8(html.data(), qsizetype(html.size()));
                if (table) {
                    item.kind = Item::Kind::Table;
                    item.id = QStringLiteral("table-%1-%2").arg(++tables).arg(hash);
                    static const QRegularExpression header(QStringLiteral("<th[^>]*>(.*?)</th>"),
                                                           QRegularExpression::DotMatchesEverythingOption);
                    const QString cell = plainOf(header.match(text).captured(1));
                    item.name = cell.isEmpty() ? tr("Table") : cell;
                } else if (block.kind == core::BlockKind::Code) {
                    item.kind = Item::Kind::Diagram;
                    item.themed = folding::diagramLanguage(block) == folding::DiagramLanguage::Mermaid;
                    item.id = QStringLiteral("figure-%1-%2").arg(++figures).arg(hash);
                    item.documentCaption = diagramTitle(QString::fromUtf8(block.text.data(), qsizetype(block.text.size())));
                    item.name = item.documentCaption.isEmpty() ? tr("Diagram") : item.documentCaption;
                } else {
                    item.kind = Item::Kind::Picture;
                    // (Its attributes quoted any way, or not at all: raw HTML's.)
                    const core::HtmlImage image = core::html_image(rust::Str(html.data(), html.size()));
                    const QString address = plainOf(QString::fromUtf8(image.src.data(), qsizetype(image.src.size())));
                    // By what it shows, not how it is described.
                    const int nth = ++addresses[address];
                    item.id = QStringLiteral("figure-%1-%2")
                                  .arg(++figures)
                                  .arg(sourceHash(QStringLiteral("picture\n%1\n%2").arg(address).arg(nth)));
                    earlier = QStringLiteral("figure-%1-%2").arg(figures).arg(hash);
                    item.name = fileNameOf(address);
                    item.documentCaption = plainOf(QString::fromUtf8(image.alt.data(), qsizetype(image.alt.size())));
                    if (item.name.isEmpty())
                        item.name = tr("Picture");
                }
                row.item = int(m_items.size());
                const auto group = item.kind == Item::Kind::Picture ? inGroup.find(index) : inGroup.end();
                if (group != inGroup.end()) {
                    item.group = group->second.first;
                    m_groups[item.group].pictures.append(row.item);
                }
                m_items.append(item);
                m_earlierIds.append(earlier);
                m_itemRows.push_back(int(m_rows.size()));
                // The other pictures of its paragraph. (They count nowhere
                // else: the ids of all others are as without them.)
                for (int i = 1; group != inGroup.end(); ++i) {
                    const auto &[g, start] = group->second;
                    if (start + i >= together[size_t(g)].pictures.size()
                        || together[size_t(g)].pictures.at(start + i).block != int(index))
                        break;
                    const QByteArray &tag = m_groupTags[size_t(g)].at(start + i);
                    const core::HtmlImage image = core::html_image(rust::Str(tag.constData(), size_t(tag.size())));
                    const QString address = plainOf(QString::fromUtf8(image.src.data(), qsizetype(image.src.size())));
                    Item other = item;
                    other.part = i;
                    const int nth = addresses.value(address) + ++others[address];
                    other.id = QStringLiteral("figure-%1.%2-%3")
                                   .arg(figures)
                                   .arg(i + 1)
                                   .arg(sourceHash(QStringLiteral("picture\n%1\n%2").arg(address).arg(nth)));
                    other.name = fileNameOf(address);
                    if (other.name.isEmpty())
                        other.name = tr("Picture");
                    other.documentCaption = plainOf(QString::fromUtf8(image.alt.data(), qsizetype(image.alt.size())));
                    m_groups[g].pictures.append(int(m_items.size()));
                    m_items.append(other);
                    m_earlierIds.append(QString());
                    m_itemRows.push_back(int(m_rows.size()));
                }
            }
        }
        for (int l = first; l <= last; ++l)
            m_lineToRow[size_t(l)] = int(m_rows.size());
        m_rows.push_back(std::move(row));
        line = last + 1;
    }
    // (Blank lines at the end show nothing: no gap rows for them.)
    for (; line < lines; ++line)
        m_lineToRow[size_t(line)] = qMax(0, int(m_rows.size()) - 1);
    m_itemKeys.clear();
    if (m_options.documentItems) {
        // A selection: its items as the document's, where they are those.
        const QList<DocumentItem> &document = *m_options.documentItems;
        // By place, source and kind (the first with them): looked up, not
        // searched for, with thousands of items.
        const auto keyOf = [](int firstLine, int lastLine, const QString &hash, QStringView kind, int part) {
            return QStringLiteral("%1:%2:%3:%4:").arg(firstLine).arg(lastLine).arg(hash).arg(part) + kind;
        };
        QHash<QString, qsizetype> byPlace;
        for (qsizetype k = 0; k < document.size(); ++k) {
            const DocumentItem &d = document.at(k);
            byPlace.tryEmplace(keyOf(d.firstLine, d.lastLine, d.sourceHash, QStringView(d.id).left(d.id.indexOf(u'-')), d.part), k);
        }
        for (int i = 0; i < m_items.size(); ++i) {
            Item &item = m_items[i];
            const QString kind = item.id.section(u'-', 0, 0);
            const QString hash = sourceHash(sourceOfLines(item.firstLine, item.lastLine));
            const auto it = byPlace.constFind(keyOf(item.firstLine + m_options.documentLine,
                                                    item.lastLine + m_options.documentLine, hash, kind, item.part));
            if (it != byPlace.cend()) {
                item.id = document.at(*it).id;
                m_earlierIds[i] = document.at(*it).earlierId;
            } else {
                // (Not a place the document's ids have.)
                item.id = kind + QStringLiteral("-s") + item.id.section(u'-', 1);
                m_earlierIds[i].clear();
            }
        }
        for (const DocumentItem &d : document) {
            ++m_itemKeys[idKey(d.id)];
            if (!d.earlierId.isEmpty())
                ++m_itemKeys[idKey(d.earlierId)];
        }
    } else {
        for (int i = 0; i < m_items.size(); ++i) {
            ++m_itemKeys[idKey(m_items.at(i).id)];
            if (!m_earlierIds.at(i).isEmpty())
                ++m_itemKeys[idKey(m_earlierIds.at(i))];
        }
    }

    // Groups: known by their pictures; those side by side one row.
    for (int g = 0; g < m_groups.size(); ++g) {
        QStringList keys;
        for (const int item : std::as_const(m_groups[g].pictures))
            keys.append(idKey(m_items.at(item).id));
        m_groups[g].id = QStringLiteral("group-%1-%2").arg(g + 1).arg(sourceHash(keys.join(u'\n')));
    }
    matchGroupChoices();
    planGroups();
    joinGroupRows();

    // Footnotes: the document's (their numbers as written), then links'
    // addresses (numbered after them, the same for the same address).
    static const QRegularExpression definition(QStringLiteral("^<div class=\"footnote\"><a name=\"fn-([^\"]*)\"></a><sup>(\\d+)</sup>"));
    QHash<QString, int> definitions; // Name -> row
    int lastNumber = 0;
    for (int r = 0; r < int(m_rows.size()); ++r) {
        const Row &row = m_rows[size_t(r)];
        if (row.gap || row.block.kind != core::BlockKind::Html)
            continue;
        if (!std::string_view(row.block.html.data(), row.block.html.size()).starts_with("<div class=\"footnote\">"))
            continue;
        const QString html = QString::fromUtf8(row.block.html.data(), qsizetype(row.block.html.size()));
        if (const QRegularExpressionMatch m = definition.match(html); m.hasMatch()) {
            definitions.insert(m.captured(1), r);
            lastNumber = qMax(lastNumber, m.captured(2).toInt());
        }
    }
    QList<std::pair<int, QString>> linkNotes; // (number, address)
    for (Row &row : m_rows) {
        if (row.gap || row.block.kind != core::BlockKind::Html)
            continue;
        const std::string_view raw(row.block.html.data(), row.block.html.size());
        if (raw.find("#fn-") == std::string_view::npos && !(m_options.linkFootnotes && row.addresses))
            continue; // (Nothing that refers to a note.)
        QString html = QString::fromUtf8(raw.data(), qsizetype(raw.size()));
        if (raw.starts_with("<div class=\"footnote\">") && definition.match(html).hasMatch())
            continue; // (Notes a note refers to stay where they are written.)
        if (m_options.linkFootnotes && row.addresses) {
            html = afterLinks(html, [&](const QString &shown) {
                int number = m_linkNumbers.value(shown);
                if (!number) {
                    number = ++lastNumber;
                    m_linkNumbers.insert(shown, number);
                    linkNotes.append({number, shown});
                }
                return QStringLiteral("<sup><a href=\"#fn-%1\">%2</a></sup>").arg(linkNoteName(number)).arg(number);
            });
        }
        row.refNames = footnotesUsed(html);
    }
    if (m_options.footnotesAtPageBottom) {
        QHash<QString, QString> linkHtml;
        for (const auto &[number, address] : std::as_const(linkNotes))
            linkHtml.insert(linkNoteName(number), QStringLiteral("<div class=\"footnote\"><a name=\"fn-%1\"></a><sup>%2</sup> %3</div>")
                                                     .arg(linkNoteName(number)).arg(number).arg(address.toHtmlEscaped()));
        for (int r = 0; r < int(m_rows.size()); ++r) {
            for (const QString &name : std::as_const(m_rows[size_t(r)].refNames)) {
                if (m_noteIndex.contains(name))
                    continue;
                Note note;
                note.name = name;
                note.firstRow = r;
                if (const int d = definitions.value(name, -1); d >= 0) {
                    note.row = d;
                    m_rows[size_t(d)].noteDefinition = true;
                } else if (linkHtml.contains(name)) {
                    note.html = linkHtml.value(name);
                } else {
                    continue;
                }
                m_noteIndex.insert(name, int(m_notes.size()));
                m_notes.push_back(note);
            }
        }
    } else if (!linkNotes.isEmpty()) {
        // At the end: after the space between blocks, in their order.
        const int end = qMax(0, lines - 1);
        Row gap;
        gap.firstLine = gap.lastLine = end;
        gap.gap = gap.spacing = true;
        gap.stale = false;
        gap.kind = md::RowKind::Gap;
        gap.tops = {0};
        m_rows.push_back(gap);
        for (const auto &[number, address] : std::as_const(linkNotes)) {
            Row row;
            row.firstLine = row.lastLine = end;
            row.synthetic = true;
            const QString html = QStringLiteral("<div class=\"footnote\"><a name=\"fn-%1\"></a><sup>%2</sup> %3</div>")
                                     .arg(linkNoteName(number)).arg(number).arg(address.toHtmlEscaped());
            row.block = htmlBlock(html);
            m_rows.push_back(std::move(row));
        }
    }
    // Each gap row's neighbours (not counting gap rows, nor what prints
    // nothing in the text), for its glue.
    const auto block = [](const Row &r) {
        return !r.gap && !r.noteDefinition && r.joinedTo < 0 && r.block.kind != core::BlockKind::Hidden;
    };
    bool heading = false;
    for (Row &r : m_rows) {
        if (block(r))
            heading = r.heading;
        else if (r.gap)
            r.afterHeading = heading;
    }
    heading = false;
    for (auto it = m_rows.rbegin(); it != m_rows.rend(); ++it) {
        if (block(*it))
            heading = it->heading;
        else if (it->gap)
            it->beforeHeading = heading;
    }
}

// Which place of its group each picture of a rendered row has.
void MarkdownSource::tellCells(const Row &row)
{
    Group &group = m_groups[row.group];
    group.summary = group.mostPerRow == 1 ? tr("one per row") : tr("%1 per row").arg(group.mostPerRow);
    for (size_t i = 0; i < row.cells.size(); ++i) {
        Item &item = m_items[row.cells[i].item];
        item.placeInGroup = int(i);
        item.groupRow = row.cells[i].row;
        item.letter = row.cells[i].letter;
    }
}

void MarkdownSource::numberItems()
{
    int figures = 0;
    int tables = 0;
    for (Group &group : m_groups) {
        group.number = 0;
        group.page = -1;
        group.parts.clear();
        group.summary = group.sideBySide ? QString() : tr("full size");
    }
    QSet<int> counted; // Groups
    for (int i = 0; i < m_items.size(); ++i) {
        Item &item = m_items[i];
        const bool beside = item.group >= 0 && m_groups.at(item.group).sideBySide && m_groups.at(item.group).shown.contains(i);
        bool numbered = choicesFor(i).number.value_or(m_options.numberFigures);
        if (beside) {
            // One figure, its pictures parts of it.
            numbered = groupChoicesFor(item.group).number.value_or(m_options.numberFigures);
            if (numbered && !counted.contains(item.group))
                m_groups[item.group].number = ++figures;
            counted.insert(item.group);
        } else if (item.part > 0 && !(m_groups.at(item.group).sideBySide)) {
            numbered = false; // (In its paragraph's figure.)
        }
        if (beside)
            item.number = 0;
        else
            item.number = !numbered ? 0 : item.kind == Item::Kind::Table ? ++tables : ++figures;
        item.placeInGroup = item.groupRow = -1;
        item.letter.clear();
        item.page = -1;
        item.rect = {};
        item.moved = item.sideways = false;
    }
    // (Those not rendered again are as they were.)
    for (const Row &row : m_rows) {
        if (row.group >= 0 && !row.stale && !row.cells.empty())
            tellCells(row);
    }
}

MarkdownSource::Row &MarkdownSource::rendered(int index)
{
    Row &row = m_rows[size_t(index)];
    if (row.stale) {
        unlist(index);
        row.madeIn.reset();
        render(row, *m_context);
        row.stale = false;
        row.made = bool(row.rendered);
        touchPictures(index);
        trimPictures();
        if (row.made && row.madeIn) {
            list(index);
            trimBlocks();
        }
    }
    return row;
}

namespace {
int blockLimitCount = MarkdownSource::blockLimit;
int pageBudgetCount = -1;
}

void MarkdownSource::setPageBudget(int pages)
{
    pageBudgetCount = pages;
}

// A backstop (should a layout go on making pages, moving on by a little
// each time): each page of text places some of a row, at least a line of
// it, or pictures that moved on, or goes on with a footnote carried over,
// by at least half the column less the rule over it (md::ReadFlow; a unit
// if the rule takes that half). So the pages are never more than four for
// each row and note up to where the text is, four for each column's height
// of them, and four for each such least part of the notes: real progress
// always fits it, however short the column.
int MarkdownSource::pageBudget()
{
    if (pageBudgetCount >= 0)
        return pageBudgetCount;
    for (const int until = qMin(m_next.row + 1, int(m_rows.size())); m_budgetRow < until; ++m_budgetRow) {
        const Row &row = m_rows[size_t(m_budgetRow)];
        m_budgetUnits += qMax(row.height, row.fullHeight);
    }
    qint64 notes = 0;
    for (const Note &note : m_notes)
        notes += note.height;
    const qint64 units = m_budgetUnits + notes;
    const qint64 carried = qMax(1, m_columnHeight / 2 - noteRule());
    const qint64 pages = 4 * (qint64(m_budgetRow) + qint64(m_notes.size())) + 4 * units / qMax(1, m_columnHeight)
                         + 4 * notes / carried + 64;
    return int(qMin<qint64>(pages, std::numeric_limits<int>::max()));
}

void MarkdownSource::setBlockLimit(int blocks)
{
    blockLimitCount = blocks < 0 ? blockLimit : qMax(1, blocks);
}

std::shared_ptr<const RenderedBlock> MarkdownSource::block(const Row &row) const
{
    if (!row.made)
        return nullptr;
    const int index = int(&row - m_rows.data());
    if (m_recording)
        m_recording->append(index);
    // What was let go, made again as it was (the same pages): again until
    // its diagram, drawn again on a worker, is in (pageWaits).
    if (row.rendered && row.madeIn && row.rendered->isPending())
        row.rendered.reset();
    bool remade = false;
    if (!row.rendered) {
        Q_ASSERT(row.madeIn);
        const RenderContext &context = *row.madeIn;
        const core::Block b = preparedBlock(row, nullptr);
        row.rendered = row.tail ? RenderedBlock::createFrom(b, sourceOf(row), context, row.tailFrom)
                                : RenderedBlock::create(b, sourceOf(row), context);
        remade = true;
    }
    if (!row.caption && !row.captionHtml.isEmpty() && row.captionIn) {
        row.caption = renderCaption(row.captionHtml, *row.captionIn, row.captionWidth);
        remade = true;
    }
    for (const Row::Cell &cell : row.cells) {
        if (!cell.text && !cell.html.isEmpty() && !cell.room.isEmpty()) {
            cell.text = renderCaption(cell.html, *row.captionIn, qRound(cell.room.width()));
            remade = true;
        }
    }
    if (row.besideIn) {
        for (const Row::Beside &b : row.beside) {
            const Row &text = m_rows[size_t(b.row)];
            if (b.block || text.gap)
                continue;
            b.block = RenderedBlock::create(preparedBlock(text, nullptr), sourceOf(text), *row.besideIn);
            remade = true;
        }
    }
    if (remade) {
        ++m_remadeCount;
        touchPictures(index);
    }
    if (row.madeIn) {
        list(index);
        trimBlocks();
    }
    return row.rendered;
}

std::shared_ptr<const RenderedBlock> MarkdownSource::noteBlock(int index) const
{
    if (index < 0 || index >= int(m_notes.size()) || m_notes[size_t(index)].stale)
        return nullptr;
    if (m_recording)
        m_recording->append(-1 - index);
    const Note &n = m_notes[size_t(index)];
    if (n.rendered && n.madeIn && n.rendered->isPending())
        n.rendered.reset();
    if (!n.rendered) {
        Q_ASSERT(n.madeIn);
        const core::Block block = n.row >= 0 ? m_rows[size_t(n.row)].block : htmlBlock(n.html);
        n.rendered = RenderedBlock::create(block, n.row >= 0 ? sourceOf(m_rows[size_t(n.row)]) : QString(),
                                           *n.madeIn);
        ++m_remadeCount;
        touchPictures(-1 - index);
    }
    if (n.madeIn) {
        list(-1 - index);
        trimBlocks();
    }
    return n.rendered;
}

bool MarkdownSource::canLetGo(int key) const
{
    return key >= 0 ? bool(m_rows[size_t(key)].madeIn) : bool(m_notes[size_t(-1 - key)].madeIn);
}

int MarkdownSource::blocksOf(int key) const
{
    if (key < 0)
        return bool(m_notes[size_t(-1 - key)].rendered);
    const Row &row = m_rows[size_t(key)];
    int count = bool(row.rendered) + bool(row.caption && !row.captionHtml.isEmpty());
    count += int(std::count_if(row.cells.begin(), row.cells.end(), [](const Row::Cell &cell) { return bool(cell.text); }));
    if (row.besideIn)
        count += int(std::count_if(row.beside.begin(), row.beside.end(), [](const Row::Beside &b) { return bool(b.block); }));
    return count;
}

// Rows by index, notes by -1 - index.
void MarkdownSource::list(int key) const
{
    const Kept &k = kept(key);
    if (k.listed) {
        m_blocks.erase(k.listedAt);
        m_blockCount -= k.weight;
    }
    k.listedAt = m_blocks.insert(m_blocks.end(), key);
    k.listed = true;
    k.weight = blocksOf(key);
    m_blockCount += k.weight;
}

void MarkdownSource::unlist(int key) const
{
    const Kept &k = kept(key);
    if (k.listed) {
        m_blocks.erase(k.listedAt);
        m_blockCount -= k.weight;
        k.listed = false;
    }
}

void MarkdownSource::letGo(int key) const
{
    unlist(key);
    if (key < 0) {
        m_notes[size_t(-1 - key)].rendered.reset();
    } else {
        const Row &row = m_rows[size_t(key)];
        row.rendered.reset();
        if (!row.captionHtml.isEmpty())
            row.caption.reset();
        for (const Row::Cell &cell : row.cells)
            cell.text.reset();
        if (row.besideIn) {
            for (const Row::Beside &b : row.beside)
                b.block.reset();
        }
    }
    // Its pictures go with it. (What stays, text beside a figure that cannot
    // be made again, still counts, where it was among those held.)
    const Kept &k = kept(key);
    const qsizetype still = heldBytesOf(key);
    m_heldBytes -= k.heldBytes - still;
    k.heldBytes = still;
    if (still == 0 && k.holding) {
        m_holding.erase(k.holdingAt);
        k.holding = false;
    }
}

void MarkdownSource::trimBlocks() const
{
    // (Not the last used: it is in use; nor the page being checked.)
    while (m_blockCount > blockLimitCount && m_blocks.size() > 1) {
        const auto last = std::prev(m_blocks.end());
        const auto it = std::find_if(m_blocks.begin(), last, [this](int key) {
            return !m_pinned.contains(key) && !m_keptPages.contains(key);
        });
        if (it == last)
            break;
        letGo(*it);
    }
}

int MarkdownSource::blocksKept() const
{
    int count = 0;
    for (const Row &row : m_rows)
        count += bool(row.rendered) + bool(row.caption)
                 + int(std::count_if(row.cells.begin(), row.cells.end(), [](const Row::Cell &cell) { return bool(cell.text); }))
                 + int(std::count_if(row.beside.begin(), row.beside.end(), [](const Row::Beside &b) { return bool(b.block); }));
    for (const Note &note : m_notes)
        count += bool(note.rendered);
    return count;
}

void MarkdownSource::markStale(int index)
{
    Row &row = m_rows[size_t(index)];
    if (!row.gap)
        row.stale = true;
    if (row.wrapOwner >= 0)
        m_rows[size_t(row.wrapOwner)].stale = true;
}

void MarkdownSource::paginate(const QSizeF &size)
{
    beginPaginate(size);
    paginateMore(-1);
}

void MarkdownSource::beginPaginate(const QSizeF &size)
{
    const int columns = qBound(1, m_options.columns, 2);
    const qreal width = qMax<qreal>(36, (size.width() - (columns - 1) * columnGap) / columns);
    qreal scale = 1;
    RenderContext ctx = context(m_options, 0, 0, &scale);
    const int columnHeight = qMax(1, qFloor(size.height() * scale));
    ctx = context(m_options, qFloor(width * scale), columnHeight, &scale);
    ctx.keptDownloads = m_downloads;

    // What has to be rendered again. (Front matter and footnotes are parsed
    // differently; page breaks before headings change only the layout.)
    if (m_parsed
        && (m_laidOut.frontMatter != m_options.frontMatter
            || m_laidOut.footnotesAtPageBottom != m_options.footnotesAtPageBottom
            || m_laidOut.linkFootnotes != m_options.linkFootnotes || m_laidOut.documentLine != m_options.documentLine
            || m_laidOut.documentItems != m_options.documentItems))
        m_parsed = false;
    // (Other pictures side by side, or sizes that were not known: other rows.)
    if (m_parsed && !m_groups.isEmpty() && planChanged())
        m_parsed = false;
    if (m_arrived && m_groupsWait)
        m_parsed = false;
    Options linked = m_laidOut;
    linked.linkAddresses = m_options.linkAddresses;
    linked.breakBeforeTopHeading = m_options.breakBeforeTopHeading;
    linked.breakAtRules = m_options.breakAtRules;
    linked.mentionMoved = m_options.mentionMoved;
    linked.fitPages = m_options.fitPages;
    const bool all = !m_parsed || !(linked == m_options) || m_renderedWidth != width;
    bool changed = all || m_laidOut.breakBeforeTopHeading != m_options.breakBeforeTopHeading
                   || m_laidOut.mentionMoved != m_options.mentionMoved || m_laidOut.fitPages != m_options.fitPages;
    if (!m_parsed)
        parse();
    if (!all && m_laidOut.breakAtRules != m_options.breakAtRules) {
        changed = true;
        for (Row &row : m_rows)
            row.stale = row.stale || row.rule;
    }
    const int gapHeight = qCeil(spacing::betweenBlocks(proportionBase(ctx.font) * ctx.lineHeight));
    if (all) {
        for (Row &row : m_rows) {
            if (row.gap)
                row.height = row.spacing ? gapHeight : 0;
            else
                row.stale = true;
        }
        for (Note &note : m_notes)
            note.stale = true;
    } else {
        // Pictures and diagrams fit the column's height.
        if (columnHeight != m_columnHeight) {
            changed = true;
            for (Row &row : m_rows)
                row.stale = row.stale || row.figures || row.item >= 0;
        }
        if (m_laidOut.linkAddresses != m_options.linkAddresses) {
            changed = true;
            for (Row &row : m_rows)
                row.stale = row.stale || row.addresses;
        }
    }
    if (m_arrived) {
        changed = true;
        for (Row &row : m_rows)
            row.stale = row.stale || row.pending;
        for (Note &note : m_notes)
            note.stale = note.stale || note.pending;
        m_arrived = false;
    }
    // (The header, footer or page range changed: the same pages.)
    if (!changed && size == m_size && (m_complete || m_flow))
        return;
    m_gapHeight = gapHeight;
    // The paragraphs that said where a figure went: as the new layout says.
    for (int r = 0; r < int(m_rows.size()); ++r) {
        if (!m_rows[size_t(r)].mention.isEmpty()) {
            m_rows[size_t(r)].mention.clear();
            markStale(r);
        }
    }
    // Text beside a figure goes with it: both made again, or neither.
    for (Row &row : m_rows) {
        if (row.beside.empty())
            continue;
        bool any = row.stale;
        for (const Row::Beside &b : row.beside)
            any = any || m_rows[size_t(b.row)].stale;
        if (!any)
            continue;
        row.stale = true;
        for (const Row::Beside &b : row.beside) {
            if (!m_rows[size_t(b.row)].gap)
                m_rows[size_t(b.row)].stale = true;
        }
    }
    m_size = size;
    m_columnWidth = width;
    m_columnHeight = columnHeight;
    m_scale = scale;
    *m_context = ctx;
    m_madeContext = std::make_shared<const RenderContext>(ctx);
    m_laidOut = m_options;
    m_renderedWidth = width;
    numberItems();

    // Sideways pages: the paper turned, 1 cm (or what the printer needs)
    // at the sides, the margins at the top and bottom as on the others.
    const QMarginsF printer = m_options.printerMargins;
    const qreal side = std::max({sidewaysMargin, printer.left(), printer.right(), printer.top(), printer.bottom()});
    if (!m_options.paper.isEmpty()) {
        const QSizeF paper = m_options.paper;
        m_sidewaysMargins = QMarginsF(side, m_options.margins.top(), side, m_options.margins.bottom());
        m_sidewaysSize = QSizeF(paper.height() - 2 * side, paper.width() - m_options.margins.top() - m_options.margins.bottom());
        if (columns == 1)
            m_overhang = QMarginsF(qMax<qreal>(0, m_options.margins.left() - printer.left()), 0,
                                   qMax<qreal>(0, m_options.margins.right() - printer.right()), 0);
        else
            m_overhang = {};
    } else {
        m_sidewaysMargins = {};
        m_sidewaysSize = size.transposed();
        m_overhang = {};
    }

    // The pages, one screen of read mode's columns after another.
    m_pages.clear();
    m_spots.clear();
    m_spotSteps = 0;
    m_detachedFrom = 0;
    m_flow = std::make_unique<md::ReadFlow>(m_source.get());
    m_flow->setKeptLines(0);
    md::Geometry geometry;
    geometry.columns = columns;
    geometry.height = columnHeight;
    geometry.width = qFloor(width * scale);
    geometry.gap = qRound(columnGap * scale);
    m_flow->setGeometry(geometry);
    m_next = md::Position();
    m_stalled.clear();
    m_flowPages = 0;
    m_budgetRow = 0;
    m_budgetUnits = 0;
    m_cutShort = false;
    m_notesPlaced.clear();
    m_complete = false;
}

// A numbered figure or table that moved away from the page being filled
// (to the next column or page, or a page of its own): the paragraph before
// its place says where it went, if that paragraph is on this page.
bool MarkdownSource::mentionMoves(const md::Screen &screen)
{
    if (!m_options.mentionMoved)
        return false;
    QList<int> moved;
    for (const md::Column &column : screen.columns) {
        for (const md::Segment &s : column.segments) {
            if (s.part == md::Segment::Part::Chip)
                moved.append(s.row);
        }
    }
    const int until = screen.atEnd ? int(m_rows.size()) : screen.end.row;
    for (int r = m_detachedFrom; r < until; ++r) {
        if (!m_rows[size_t(r)].stale && m_rows[size_t(r)].detached)
            moved.append(r);
    }
    bool changed = false;
    for (const int r : std::as_const(moved)) {
        const int index = m_rows[size_t(r)].item;
        const int group = m_rows[size_t(r)].group;
        const int number = group >= 0 ? m_groups.at(group).number : index >= 0 ? m_items.at(index).number : 0;
        if (number <= 0)
            continue;
        const QString label = group < 0 && m_items.at(index).kind == Item::Kind::Table ? tr("Table %1").arg(number)
                                                                                       : tr("Figure %1").arg(number);
        int p = r - 1;
        while (p >= 0 && (m_rows[size_t(p)].gap || m_rows[size_t(p)].block.kind == core::BlockKind::Hidden
                          || m_rows[size_t(p)].noteDefinition))
            --p;
        if (p < 0 || !m_rows[size_t(p)].mentionable)
            continue;
        // Only on this page: the pages before are done.
        if (p < m_next.row || (p == m_next.row && (m_next.y > 0 || m_next.floatRow >= 0)))
            continue;
        if (m_rows[size_t(p)].mention.contains(label))
            continue;
        m_rows[size_t(p)].mention.append(label);
        markStale(p);
        changed = true;
    }
    return changed;
}

namespace {

bool emptyScreen(const md::Screen &screen)
{
    return std::all_of(screen.columns.begin(), screen.columns.end(), [](const md::Column &c) {
        return c.segments.empty() && c.bottom.empty() && c.footnotes.empty();
    });
}

} // namespace

bool MarkdownSource::paginateMore(int milliseconds)
{
    if (m_complete || !m_flow)
        return true;
    QElapsedTimer timer;
    timer.start();
    const int rows = int(m_rows.size());
    while (m_next.row < rows || m_next.floatRow >= 0 || m_next.noteY >= 0) {
        md::Screen screen = m_flow->fill(m_next);
        // The paragraphs before figures that moved say so: the page again.
        for (int again = 0; again < 2 && mentionMoves(screen); ++again) {
            m_flow->forgetRows();
            screen = m_flow->fill(m_next);
        }
        if (emptyScreen(screen))
            break;
        const int page = int(m_pages.size());
        const size_t before = m_spots.size();
        for (const md::Column &column : screen.columns) {
            for (const md::Segment &s : column.segments) {
                if (s.part == md::Segment::Part::Row && !m_rows[size_t(s.row)].gap)
                    m_spots.push_back({s.row, s.yFrom, page});
            }
            for (const md::Segment &s : column.bottom)
                m_spots.push_back({s.row, 0, page});
        }
        m_pages.push_back({std::move(screen.columns), false, {}});
        for (const md::Column &column : m_pages.back().columns)
            markNotesPlaced(column.footnotes);
        placeItems(page);
        addDetachedPages(screen.atEnd ? rows : screen.end.row);
        // In document order (pictures that moved come after what follows
        // them): this page's, then merged with the pages before.
        orderSpots(before);
        if (screen.atEnd || screen.end == m_next)
            break;
        // A page may end where it began in the text, having placed what
        // moved on from the page before (a figure that leaves too little
        // room for two lines under it) or a footnote carried over: it goes
        // on from there. Should it come back to a place it was at since the
        // text last moved on, it would go round for ever: it stops.
        if (std::pair(screen.end.row, screen.end.y) > std::pair(m_next.row, m_next.y)) {
            m_stalled.clear();
        } else {
            if (std::find(m_stalled.begin(), m_stalled.end(), screen.end) != m_stalled.end())
                break;
            m_stalled.push_back(m_next);
        }
        m_next = screen.end;
        if (++m_flowPages >= pageBudget()) {
            // (Never so for real text: see pageBudget. Said, not hidden.)
            m_cutShort = true;
            qWarning("Print layout stopped after %d pages, before the end of the text", m_flowPages);
            break;
        }
        if (milliseconds >= 0 && timer.elapsed() >= milliseconds)
            return false;
    }
    const size_t before = m_spots.size();
    addDetachedPages(rows);
    orderSpots(before);
    finish();
    return true;
}

void MarkdownSource::orderSpots(size_t from)
{
    const auto order = [](const Spot &a, const Spot &b) { return std::pair(a.row, a.y) < std::pair(b.row, b.y); };
    const auto middle = m_spots.begin() + qsizetype(from);
    if (middle == m_spots.end())
        return;
    m_spotSteps += m_spots.end() - middle;
    std::stable_sort(middle, m_spots.end(), order);
    // Only the spots before that come after the first of these (pictures
    // that moved on) are merged with them: those before it stay before all
    // of them, as a merge of all would leave them. (Merging all of them made
    // each page go over every spot before it.)
    const auto first = std::upper_bound(m_spots.begin(), middle, *middle, order);
    m_spotSteps += m_spots.end() - first;
    std::inplace_merge(first, middle, m_spots.end(), order);
}

// Where the pictures of a group are: its part from yFrom to yTo at y (units)
// in a column of page `index`.
void MarkdownSource::placeGroup(const Row &row, int index, int yFrom, int yTo, qreal y, qreal columnLeft)
{
    Group &group = m_groups[row.group];
    if (group.page < 0)
        group.page = index;
    const QPointF origin(columnLeft + row.x / m_scale, (y - yFrom) / m_scale);
    QRectF all;
    for (const Row::Cell &cell : row.cells) {
        if (cell.picture.center().y() < yFrom || cell.picture.center().y() >= yTo)
            continue;
        Item &item = m_items[cell.item];
        item.page = index;
        item.rect = QRectF(cell.picture.topLeft() / m_scale + origin, cell.picture.size() / m_scale);
        all |= item.rect;
        if (!cell.room.isEmpty())
            all |= QRectF(cell.room.topLeft() / m_scale + origin, cell.room.size() / m_scale);
    }
    if (row.caption && row.captionTop >= yFrom && row.captionTop < yTo)
        all |= QRectF(origin + QPointF(0, row.captionTop / m_scale), QSizeF(row.captionWidth, row.caption->height()) / m_scale);
    if (all.isEmpty())
        return;
    // (Two columns: a part in each.)
    group.parts.append({index, all, QPointF(columnLeft, (y - yFrom) / m_scale)});
}

// Where the items on a page are, and which moved away from it.
void MarkdownSource::placeItems(int index)
{
    const Page &page = m_pages[size_t(index)];
    const qreal columnLeft = m_columnWidth + columnGap;
    for (int c = 0; c < int(page.columns.size()); ++c) {
        const md::Column &column = page.columns[size_t(c)];
        const auto place = [&](const md::Segment &s, int y, int h) {
            const Row &row = m_rows[size_t(s.row)];
            if (row.group >= 0)
                placeGroup(row, index, s.yFrom, s.yTo, y, c * columnLeft);
            if (row.item < 0)
                return;
            Item &item = m_items[row.item];
            if (item.page >= 0)
                return;
            item.page = index;
            const qreal width = row.figureWidth > 0 ? row.figureWidth : m_columnWidth * m_scale;
            item.rect = QRectF(c * columnLeft + row.figureLeft / m_scale, y / m_scale, width / m_scale, h / m_scale);
            if (item.group < 0)
                return;
            if (Group &group = m_groups[item.group]; group.page < 0 && !group.sideBySide)
                group.page = index;
            // The others of its paragraph are with it.
            for (int i = row.item + 1; i < m_items.size() && m_items.at(i).part > 0 && m_itemRows[size_t(i)] == s.row; ++i) {
                m_items[i].page = index;
                m_items[i].rect = item.rect;
            }
        };
        int y = 0;
        for (const md::Segment &s : column.segments) {
            if (s.part == md::Segment::Part::Chip && m_rows[size_t(s.row)].item >= 0)
                m_items[m_rows[size_t(s.row)].item].moved = true;
            if (s.part != md::Segment::Part::Row)
                continue;
            const int h = m_flow ? m_flow->drawnHeight(s) : s.yTo - s.yFrom;
            place(s, y, h);
            y += h;
        }
        y = m_columnHeight - column.reserved();
        for (const md::Segment &s : column.bottom) {
            place(s, y, s.yTo - s.yFrom);
            y += s.yTo - s.yFrom;
        }
    }
}

// The pages of rows on pages of their own (a figure alone, a table or
// equation sideways, a table split by columns), after the page their place
// is on: from where the last such pages were added up to `until`.
void MarkdownSource::addDetachedPages(int until)
{
    for (int r = m_detachedFrom; r < until && r < int(m_rows.size()); ++r) {
        Row &row = m_rows[size_t(r)];
        if (row.stale || !row.detached || !row.made)
            continue;
        const std::shared_ptr<const RenderedBlock> b = block(row);
        const int first = int(m_pages.size());
        const qreal pageWidth = row.sideways ? m_sidewaysSize.width() * m_scale : m_columnWidth * m_scale;
        const int pageHeight = row.sideways ? qMax(1, qFloor(m_sidewaysSize.height() * m_scale)) : m_columnHeight;
        const bool figure = row.item >= 0 && m_items.at(row.item).kind != Item::Kind::Table;
        if (row.group >= 0) {
            // As many of its rows on each page as fit (all of them in the middle).
            for (int y = 0; y < row.fullHeight;) {
                int to = row.fullHeight;
                if (to - y > pageHeight) {
                    to = y + pageHeight;
                    for (const int cut : std::as_const(row.pieceCuts)) {
                        if (cut > y && cut <= y + pageHeight)
                            to = cut;
                    }
                }
                Page page;
                Piece piece{r, y, to};
                piece.y = y == 0 && to == row.fullHeight ? (pageHeight - row.fullHeight) / 2 : 0;
                placeGroup(row, int(m_pages.size()), y, to, piece.y, 0);
                page.pieces.push_back(piece);
                m_pages.push_back(std::move(page));
                y = to;
            }
            m_spots.push_back({r, 0, first});
            continue;
        }
        // The footnotes first referred to in [from, to) of the row and not
        // placed yet, and how high they are with the rule over them: they go
        // at the foot of the page with that part (the flow never sees them:
        // the row is not in the text).
        QSet<int> placedNotes;
        const auto notesIn = [&](int from, int to) {
            std::vector<int> ids;
            for (const auto &[y, n] : std::as_const(row.refs)) {
                if (y >= from && y < to && !placedNotes.contains(n) && !m_source->footnotePlaced(n)
                    && std::find(ids.begin(), ids.end(), n) == ids.end())
                    ids.push_back(n);
            }
            std::sort(ids.begin(), ids.end());
            return ids;
        };
        const auto notesHeight = [&](const std::vector<int> &ids) {
            int h = ids.empty() ? 0 : noteRule();
            for (const int n : ids)
                h += note(n).height;
            return h;
        };
        // Adds the page with the notes `ids` at its foot, under what it
        // shows down to partBottom: all of them if they fit, else as much as
        // does (the last cut after a line) from partBottom on, the rest at
        // the top of pages of their own after it. (They ran off the page.)
        const auto addPage = [&](Page page, const std::vector<int> &ids, int partBottom) {
            for (const int n : ids) {
                placedNotes.insert(n);
                markNotePlaced(n);
            }
            if (const int h = notesHeight(ids); h <= pageHeight - partBottom) {
                page.notesTop = pageHeight - h;
                page.noteRule = noteRule();
                for (const int n : ids)
                    page.notes.push_back({n, 0, note(n).height, false, 0, md::Segment::Part::Footnote});
                m_pages.push_back(std::move(page));
                return;
            }
            size_t i = 0;
            int from = 0;
            int top = partBottom;
            while (i < ids.size()) {
                // The rule takes at most half the room left, so that some of
                // the notes fit under it, all on the page (on a page shorter
                // than the rule they were all under it, past the foot).
                const int rule = qMin(noteRule(), qMax(0, (pageHeight - top) / 2));
                page.notesTop = top;
                page.noteRule = rule;
                int y = top + rule;
                bool any = false;
                while (i < ids.size()) {
                    const Note &n = note(ids[i]);
                    const int left = pageHeight - y;
                    int to = n.height;
                    if (n.height - from > left) {
                        // After the deepest line that fits; on a page of
                        // nothing else, where the page ends if no line does.
                        to = from;
                        for (const int t : n.tops) {
                            if (t > from && t - from <= left)
                                to = t;
                        }
                        if (to <= from && !any && page.pieces.empty())
                            to = qMin(n.height, from + qMax(1, left));
                    }
                    if (to > from) {
                        page.notes.push_back({ids[i], from, to, false, 0, md::Segment::Part::Footnote});
                        y += to - from;
                        any = true;
                    }
                    if (to < n.height) {
                        from = qMax(from, to);
                        break;
                    }
                    from = 0;
                    ++i;
                }
                if (page.notes.empty())
                    page.noteRule = 0;
                const bool sideways = page.sideways;
                m_pages.push_back(std::move(page));
                page = Page();
                page.sideways = sideways;
                top = 0;
            }
        };
        if (figure) {
            Page page;
            Piece piece{r, 0, row.fullHeight};
            const std::vector<int> ids = m_options.footnotesAtPageBottom ? notesIn(0, row.fullHeight + 1) : std::vector<int>();
            piece.y = qMax(0, (pageHeight - notesHeight(ids) - row.fullHeight) / 2);
            page.pieces.push_back(piece);
            addPage(std::move(page), ids, piece.y + row.fullHeight);
        } else {
            const qreal scale = row.detachedScale;
            const qreal natural = b->contentWidth() * scale;
            const int slices = qMax<int>(1, int(row.slices.size()));
            // Where the pages cut it (the same for each slice of a split
            // table), and the notes at the foot of each (with the first slice).
            struct Part
            {
                int y, to, header;
                std::vector<int> notes;
            };
            std::vector<Part> parts;
            const int height = row.fullHeight;
            // The header row again over each part after the first, unless it
            // takes more than half the page (as in a column: md::ReadFlow).
            const bool repeat = row.headerHeight > 0 && row.headerHeight <= pageHeight / 2;
            for (int y = 0; y < height;) {
                const int header = repeat && y > 0 && y > row.blockTop ? row.headerHeight : 0;
                const auto end = [&](int room) {
                    int to = qMin(height, y + room);
                    if (to < height) {
                        int best = 0;
                        for (const int c : std::as_const(row.pieceCuts)) {
                            if (c > y && c <= y + room)
                                best = c;
                        }
                        if (best > y)
                            to = best;
                    }
                    return to;
                };
                const int room = qMax(1, pageHeight - header);
                int to = end(room);
                std::vector<int> ids = m_options.footnotesAtPageBottom ? notesIn(y, to) : std::vector<int>();
                if (!ids.empty()) {
                    // Room for them under it (the part keeps at least half
                    // the page): it may end higher, with fewer notes.
                    // (At least a unit of it: else a page of nothing, for ever.)
                    const int less = qMax(1, qMax(room / 2, room - notesHeight(ids)));
                    if (to - y > less) {
                        to = end(less);
                        ids = notesIn(y, to);
                    }
                }
                Q_ASSERT(to > y);
                to = qMax(to, y + 1);
                for (const int n : ids)
                    placedNotes.insert(n);
                parts.push_back({y, to, header, std::move(ids)});
                y = to;
            }
            placedNotes.clear();
            for (int k = 0; k < slices; ++k) {
                qreal shown = natural;
                if (!row.slices.empty()) {
                    const RenderedBlock::TableGrid *grid = b->tableGrid();
                    const auto &xs = grid->xs;
                    const auto [a, e] = row.slices[size_t(k)];
                    shown = ((xs[1] - xs[0]) + (xs[size_t(e)] - xs[size_t(a)])) * scale;
                }
                const qreal x = qMax<qreal>(0, (pageWidth - shown) / 2);
                for (const Part &part : parts) {
                    Page page;
                    page.sideways = row.sideways;
                    Piece piece{r, part.y, part.to, part.header > 0, row.slices.empty() ? -1 : k};
                    piece.x = x;
                    page.pieces.push_back(piece);
                    addPage(std::move(page), k == 0 ? part.notes : std::vector<int>(), part.header + part.to - part.y);
                }
            }
        }
        m_spots.push_back({r, 0, first});
        if (row.item >= 0) {
            Item &item = m_items[row.item];
            item.page = first;
            item.moved = true;
            item.sideways = row.sideways;
            const Piece &piece = m_pages[size_t(first)].pieces.front();
            const qreal width = figure ? row.figureWidth : b->contentWidth() * row.detachedScale;
            const qreal left = figure ? row.figureLeft : piece.x;
            item.rect = QRectF(left / m_scale, piece.y / m_scale, width / m_scale,
                               (piece.yTo - piece.yFrom) / m_scale);
        }
    }
    m_detachedFrom = qMax(m_detachedFrom, until);
}

void MarkdownSource::markNotePlaced(int note)
{
    if (note < 0)
        return;
    if (size_t(note) >= m_notesPlaced.size())
        m_notesPlaced.resize(size_t(note) + 1, false);
    m_notesPlaced[size_t(note)] = true;
}

void MarkdownSource::markNotesPlaced(const std::vector<md::Segment> &notes)
{
    for (const md::Segment &s : notes)
        markNotePlaced(s.row);
}

void MarkdownSource::finish()
{
    m_complete = true;
    m_flow.reset();
}

bool MarkdownSource::hasPageAt(int position) const
{
    if (m_complete)
        return true;
    const auto it = std::upper_bound(m_lineStarts.cbegin(), m_lineStarts.cend(), position);
    const int line = qBound(0, int(it - m_lineStarts.cbegin()) - 1, int(m_lineStarts.size()) - 1);
    const int row = m_lineToRow.empty() ? 0 : m_lineToRow[size_t(line)];
    // The pages so far end past it, and no picture before it waits to move on.
    return m_flow && m_next.row > row && (m_next.floatRow < 0 || m_next.floatRow > row);
}

QStringList MarkdownSource::renderedTexts() const
{
    QStringList result;
    int last = -1;
    for (const Spot &spot : m_spots) {
        const Row &row = m_rows[size_t(spot.row)];
        if (spot.row == last || !row.made || row.kind == md::RowKind::Gap)
            continue;
        last = spot.row;
        result.append(block(row)->renderedText());
    }
    return result;
}

int MarkdownSource::pageCount() const
{
    return qMax(1, int(m_pages.size()));
}

// A row at `top` of the column (units): the block, and a figure's or
// table's caption and the text beside a figure; a figure drawn to
// `scaledTo` high (its caption as it is).
void MarkdownSource::paintRow(QPainter &painter, const Row &row, qreal top, qreal width, int scaledTo) const
{
    if (!row.made)
        return;
    // (After it is drawn: its pictures read again if they were let go.)
    const auto touch = qScopeGuard([&] { touchPictures(row); });
    const std::shared_ptr<const RenderedBlock> held = block(row);
    const RenderedBlock &b = *held;
    const qreal room = m_options.numberEquations ? equationRoom() : 0;
    if (row.group >= 0) {
        // (Only what shows of it: text cut off is still text in a PDF.)
        const QRectF clip = painter.hasClipping() ? painter.clipBoundingRect() : QRectF(-1e6, -1e6, 2e6, 2e6);
        b.paint(painter, QPointF(row.x, top), row.paintWidth);
        const auto text = [&](const RenderedBlock &block, const QPointF &at) {
            if (at.y() < clip.bottom() - 0.5 && at.y() + block.height() > clip.top() + 0.5)
                block.paint(painter, at, block.contentWidth());
        };
        for (const Row::Cell &cell : row.cells) {
            if (cell.text)
                text(*cell.text, QPointF(row.x, top) + cell.room.topLeft());
        }
        if (row.caption)
            text(*row.caption, QPointF(row.captionX, top + row.captionTop));
        return;
    }
    if (row.item >= 0 && m_items.at(row.item).kind != Item::Kind::Table) {
        qreal s = 1;
        if (scaledTo > 0 && row.figureBottom > 0)
            s = qBound<qreal>(0.01, (scaledTo - (row.height - row.figureBottom)) / qreal(row.figureBottom), 1);
        const qreal lost = row.figureWidth * (1 - s);
        const qreal shift = row.align == ItemAlign::Centre ? lost / 2 : row.align == ItemAlign::Right ? lost : 0;
        painter.save();
        painter.translate(row.figureLeft + shift, top);
        painter.scale(s, s);
        b.paint(painter, QPointF(row.x - row.figureLeft, 0), row.paintWidth > 0 ? row.paintWidth : width);
        painter.restore();
        if (row.caption) {
            const qreal y = top + row.figureBottom * s + (row.captionTop - row.figureBottom);
            row.caption->paint(painter, QPointF(row.captionX, y), row.caption->contentWidth());
        }
        for (const Row::Beside &beside : row.beside) {
            if (!beside.block)
                continue;
            painter.save();
            painter.setClipRect(QRectF(row.besideX - 2, top + beside.top, beside.block->contentWidth() + 4, beside.height),
                                Qt::IntersectClip);
            beside.block->paint(painter, QPointF(row.besideX, top + beside.top), beside.block->contentWidth());
            painter.restore();
        }
        return;
    }
    if (row.item >= 0) {
        if (row.caption)
            row.caption->paint(painter, QPointF(row.captionX, top + row.captionTop), row.caption->contentWidth());
        painter.save();
        painter.translate(row.x, top + row.blockTop);
        painter.scale(row.scale, row.scale);
        b.paint(painter, QPointF(0, 0), b.contentWidth());
        painter.restore();
        return;
    }
    if (row.scale != 1) {
        painter.save();
        painter.translate(0, top);
        painter.scale(row.scale, row.scale);
        b.paint(painter, QPointF(0, 0), b.contentWidth());
        painter.restore();
    } else if (row.equation > 0 && room > 0) {
        // In the middle of the room it was rendered for, its number at the right.
        b.paint(painter, QPointF(room, top), width - 2 * room);
        painter.save();
        painter.setFont(m_context->font);
        painter.setPen(theme::color(theme::Role::text));
        painter.drawText(QRectF(width - room, top, room, b.height()),
                         Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("(%1)").arg(row.equation));
        painter.restore();
    } else {
        b.paint(painter, QPointF(0, top), width);
    }
}

void MarkdownSource::paintColumn(QPainter &painter, const md::Column &column, qreal width) const
{
    // Tables may reach into the side margins.
    const qreal left = -m_overhang.left() * m_scale - 2;
    const qreal right = width + m_overhang.right() * m_scale + 2;
    qreal y = 0;
    for (const md::Segment &s : column.segments) {
        if (s.part != md::Segment::Part::Row)
            continue;
        const Row &row = m_rows[size_t(s.row)];
        y += s.glue; // (A gap's, which draws nothing.)
        if (!row.made) {
            y += s.yTo - s.yFrom;
            continue;
        }
        if (s.repeatHeader) {
            // The table's header row, again over the part that goes on here.
            painter.save();
            painter.setClipRect(QRectF(left, y, right - left, row.headerHeight), Qt::IntersectClip);
            paintRow(painter, row, y - row.headerTop, width);
            painter.restore();
            y += row.headerHeight;
        }
        const qreal h = s.scaledTo > 0 ? s.scaledTo : s.yTo - s.yFrom;
        if (h <= 0)
            continue;
        painter.save();
        painter.setClipRect(QRectF(left, y, right - left, h), Qt::IntersectClip);
        paintRow(painter, row, y - s.yFrom, width, s.scaledTo);
        painter.restore();
        if (s.yTo < row.height && row.kind == md::RowKind::Table) {
            // A table cut here: its line closes the part.
            const std::shared_ptr<const RenderedBlock> held = block(row);
            const RenderedBlock &b = *held;
            const RenderedBlock::TableGrid *grid = b.tableGrid();
            if (grid && b.breaks().lineColor.isValid()) {
                const qreal from = row.x + grid->xs.front() * row.scale;
                const qreal to = qMin<qreal>(right, row.x + grid->xs.back() * row.scale);
                if (to > from)
                    painter.fillRect(QRectF(from, y + h - 1, to - from, 1), b.breaks().lineColor);
            }
        }
        y += h;
    }
    // The foot: pictures placed at the bottom, then footnotes under a rule.
    y = m_columnHeight - column.reserved();
    for (const md::Segment &s : column.bottom) {
        const Row &row = m_rows[size_t(s.row)];
        painter.save();
        painter.setClipRect(QRectF(left, y, right - left, s.yTo - s.yFrom), Qt::IntersectClip);
        paintRow(painter, row, y, width);
        painter.restore();
        y += s.yTo - s.yFrom;
    }
    if (!column.footnotes.empty()) {
        const qreal rule = noteRule();
        painter.fillRect(QRectF(0, y + rule * 0.4, width / 3, qMax<qreal>(1, 0.5 * m_scale)), footnoteRuleColor);
        y += rule;
        for (const md::Segment &s : column.footnotes) {
            const std::shared_ptr<const RenderedBlock> held = noteBlock(s.row);
            if (!held)
                continue;
            const RenderedBlock &b = *held;
            painter.save();
            painter.setClipRect(QRectF(-2, y, width + 4, s.yTo - s.yFrom), Qt::IntersectClip);
            b.paint(painter, QPointF(0, y - s.yFrom), width);
            painter.restore();
            touchPictures(-1 - s.row); // (Its pictures read when drawn.)
            y += s.yTo - s.yFrom;
        }
    }
}

void MarkdownSource::paintPage(QPainter &painter, int index) const
{
    if (index < 0 || index >= int(m_pages.size()))
        return;
    const theme::PaperColors paper;
    const Page &page = m_pages[size_t(index)];
    const qreal width = qFloor(m_columnWidth * m_scale);
    if (!page.pieces.empty() || !page.notes.empty()) {
        // A page of its own (or of the rest of its footnotes).
        painter.save();
        painter.scale(1 / m_scale, 1 / m_scale);
        for (const Piece &piece : page.pieces) {
            const Row &row = m_rows[size_t(piece.row)];
            if (!row.made)
                continue;
            const auto touch = qScopeGuard([&] { touchPictures(row); });
            const std::shared_ptr<const RenderedBlock> b = block(row); // (And its caption.)
            qreal y = piece.y;
            const qreal pageWidth = page.sideways ? m_sidewaysSize.width() * m_scale : width;
            const auto paintPart = [&](qreal top, int from, int to) {
                // The row from `from` to `to` at `top`; a slice of a split table's columns.
                if (piece.slice < 0) {
                    painter.save();
                    painter.setClipRect(QRectF(-2, top, pageWidth + 4, to - from), Qt::IntersectClip);
                    if (row.group >= 0 || (row.item >= 0 && m_items.at(row.item).kind != Item::Kind::Table)) {
                        paintRow(painter, row, top - from, width);
                    } else {
                        if (row.caption && from < row.blockTop)
                            row.caption->paint(painter, QPointF(piece.x + (b->contentWidth() * row.detachedScale
                                                                           - row.caption->contentWidth()) / 2,
                                                                top - from + row.captionTop),
                                               row.caption->contentWidth());
                        painter.translate(piece.x, top - from + row.blockTop);
                        painter.scale(row.detachedScale, row.detachedScale);
                        b->paint(painter, QPointF(0, 0), b->contentWidth());
                    }
                    painter.restore();
                    return;
                }
                const RenderedBlock::TableGrid *grid = b->tableGrid();
                const auto &xs = grid->xs;
                const auto [a, e] = row.slices[size_t(piece.slice)];
                const qreal s = row.detachedScale;
                const qreal firstWidth = (xs[1] - xs[0]) * s;
                const qreal sliceWidth = (xs[size_t(e)] - xs[size_t(a)]) * s;
                if (row.caption && from < row.blockTop)
                    row.caption->paint(painter, QPointF(piece.x + (firstWidth + sliceWidth - row.caption->contentWidth()) / 2,
                                                        top - from + row.captionTop),
                                       row.caption->contentWidth());
                const qreal blockTop = qMax<qreal>(top, top - from + row.blockTop);
                // The first column, then the slice's columns beside it.
                const auto paintColumns = [&](qreal x0, qreal x1, qreal at) {
                    painter.save();
                    painter.setClipRect(QRectF(at, blockTop, (x1 - x0) * s + 1, top + to - from - blockTop),
                                        Qt::IntersectClip);
                    painter.translate(at - x0 * s, top - from + row.blockTop);
                    painter.scale(s, s);
                    b->paint(painter, QPointF(0, 0), b->contentWidth());
                    painter.restore();
                };
                paintColumns(xs[0], xs[1], piece.x);
                paintColumns(xs[size_t(a)], xs[size_t(e)], piece.x + firstWidth);
            };
            if (piece.header) {
                paintPart(y, row.headerTop, row.headerTop + row.headerHeight);
                y += row.headerHeight;
            }
            paintPart(y, piece.yFrom, piece.yTo);
        }
        if (!page.notes.empty()) {
            // Its footnotes at its foot, under a rule, as in a column: in the
            // room kept for it, none if there is none (a page shorter than
            // the rule, see addDetachedPages; it was drawn over the notes).
            const qreal rule = page.noteRule;
            qreal y = page.notesTop;
            if (rule > 0) {
                const qreal stroke = qMin<qreal>(qMax<qreal>(1, 0.5 * m_scale), rule);
                painter.fillRect(QRectF(0, y + qMin(rule * 0.4, rule - stroke), width / 3, stroke), footnoteRuleColor);
            }
            y += rule;
            for (const md::Segment &s : page.notes) {
                const std::shared_ptr<const RenderedBlock> noteHeld = noteBlock(s.row);
                if (!noteHeld)
                    continue;
                painter.save();
                painter.setClipRect(QRectF(-2, y, width + 4, s.yTo - s.yFrom), Qt::IntersectClip);
                noteHeld->paint(painter, QPointF(0, y - s.yFrom), width);
                painter.restore();
                touchPictures(-1 - s.row); // (Its pictures read when drawn.)
                y += s.yTo - s.yFrom;
            }
        }
        painter.restore();
        trimPictures();
        return;
    }
    for (int c = 0; c < int(page.columns.size()); ++c) {
        painter.save();
        painter.translate(c * (m_columnWidth + columnGap), 0);
        painter.scale(1 / m_scale, 1 / m_scale);
        paintColumn(painter, page.columns[size_t(c)], width);
        painter.restore();
    }
    trimPictures();
}

int MarkdownSource::pageAt(int position) const
{
    if (m_spots.empty())
        return 0;
    const auto it = std::upper_bound(m_lineStarts.cbegin(), m_lineStarts.cend(), position);
    const int line = qBound(0, int(it - m_lineStarts.cbegin()) - 1, int(m_lineStarts.size()) - 1);
    int row = m_source->rowForLine(line);
    int y = 0;
    if (size_t(row) < m_rows.size() && m_rows[size_t(row)].joinedTo >= 0)
        row = m_rows[size_t(row)].joinedTo;
    if (size_t(row) < m_rows.size() && m_rows[size_t(row)].group >= 0) {
        // The page of the picture the line is of.
        for (const Item &item : m_items) {
            if (item.group == m_rows[size_t(row)].group && item.placeInGroup >= 0 && item.page >= 0 && item.firstLine <= line
                && line <= item.lastLine)
                return item.page;
        }
    } else if (row < int(m_rows.size()) && m_rows[size_t(row)].firstLine <= line) {
        const Row &r = m_rows[size_t(row)];
        y = m_source->yOfLine(row, line);
        // Text and code: the laid-out line holding the character, as the
        // Visual view places a caret there (VisualView's paintCarets).
        const std::shared_ptr<const RenderedBlock> b = block(r);
        if (b && (b->kind() == RenderedBlock::Kind::Rich || b->kind() == RenderedBlock::Kind::Code)) {
            const int from = m_lineStarts[size_t(r.firstLine)];
            const int to = size_t(r.lastLine + 1) < m_lineStarts.size() ? m_lineStarts[size_t(r.lastLine + 1)] - 1
                                                                         : int(m_text.size());
            const QStringView before = QStringView(m_text).mid(from, qBound(from, position, to) - from);
            int k = int(before.size() - before.count(u'\r')); // As render() made the block, without CRs.
            if (b->kind() == RenderedBlock::Kind::Rich) {
                QString source = m_text.mid(from, to - from);
                source.remove(u'\r');
                // Links' addresses added after them are not in the source:
                // matched without them, then counted in again.
                const QString rendered = b->renderedText();
                QString matched;
                QList<std::pair<int, int>> added; // (where in `matched`, length)
                qsizetype at = 0;
                for (const QString &address : std::as_const(r.added)) {
                    const qsizetype found = rendered.indexOf(address, at);
                    if (found < 0)
                        continue;
                    matched += QStringView(rendered).mid(at, found - at);
                    added.append({int(matched.size()), int(address.size())});
                    at = found + address.size();
                }
                matched += QStringView(rendered).mid(at);
                k = renderedOffsetFor(matched, source, k);
                int shift = 0;
                for (const auto &[where, length] : std::as_const(added)) {
                    if (where < k)
                        shift += length;
                }
                k += shift;
            }
            if (const std::optional<QRectF> caret = b->caretRect(k)) {
                const qreal top = caret->top() * r.scale;
                for (const int t : r.tops) {
                    if (t > top + 0.5)
                        break;
                    y = t;
                }
            }
        }
    }
    // The last part that starts at or before the place; a place on a blank
    // line that was not printed is on the page of what follows it.
    auto spot = std::upper_bound(m_spots.cbegin(), m_spots.cend(), std::pair(row, y),
                                 [](const std::pair<int, int> &p, const Spot &s) { return p < std::pair(s.row, s.y); });
    if (spot != m_spots.cbegin() && (spot - 1)->row == row)
        return (spot - 1)->page;
    if (spot == m_spots.cend())
        return m_spots.back().page;
    return spot->page;
}

QList<int> MarkdownSource::pageKeys(int index) const
{
    // As paintPage and paintColumn paint them (paintedKeys checks that).
    QList<int> keys;
    if (index < 0 || index >= int(m_pages.size()))
        return keys;
    const Page &page = m_pages[size_t(index)];
    const auto row = [&](int r) {
        if (m_rows[size_t(r)].made)
            keys.append(r);
    };
    if (!page.pieces.empty() || !page.notes.empty()) {
        for (const Piece &piece : page.pieces)
            row(piece.row);
        for (const md::Segment &s : page.notes)
            keys.append(-1 - s.row);
        return keys;
    }
    for (const md::Column &column : page.columns) {
        for (const md::Segment &s : column.segments) {
            if (s.part == md::Segment::Part::Row)
                row(s.row);
        }
        for (const md::Segment &s : column.bottom)
            row(s.row);
        for (const md::Segment &s : column.footnotes)
            keys.append(-1 - s.row);
    }
    return keys;
}

bool MarkdownSource::pageMayWait(int index) const
{
    // (Footnotes print as text: a diagram in one prints as code.)
    const QList<int> keys = pageKeys(index);
    return std::any_of(keys.begin(), keys.end(), [this](int key) {
        return key >= 0 && folding::diagramLanguage(m_rows[size_t(key)].block) != folding::DiagramLanguage::None;
    });
}

QList<int> MarkdownSource::paintedKeys(int index) const
{
    QList<int> keys;
    m_recording = &keys;
    QImage image(10, 10, QImage::Format_RGB32);
    QPainter painter(&image);
    paintPage(painter, index);
    painter.end();
    m_recording = nullptr;
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

bool MarkdownSource::pageWaits(int index) const
{
    // (A block that waits from the first, not made again, is laid out
    // again when its diagram comes: isPending.) Each block of the page
    // touched, as painting touches it: what is let go past the limit is
    // other pages' (else a block of this page found made could go, and be
    // made again waiting, the cache having lost its drawing: the page
    // waiting again as it is painted). And the page is held whole while it
    // is checked, whatever the limits: a page whose blocks alone are past
    // them, let go as they were made, would wait for ever.
    const QList<int> keys = pageKeys(index);
    m_pinned = QSet<int>(keys.begin(), keys.end());
    const auto unpin = qScopeGuard([this] { m_pinned.clear(); });
    bool waits = false;
    for (const int key : keys) {
        if (key >= 0) {
            const Row &row = m_rows[size_t(key)];
            const std::shared_ptr<const RenderedBlock> b = block(row);
            waits = waits || (b && row.madeIn && b->isPending());
            if (b)
                touchPictures(key);
        } else {
            const std::shared_ptr<const RenderedBlock> b = noteBlock(-1 - key);
            waits = waits || (b && m_notes[size_t(-1 - key)].madeIn && b->isPending());
            if (b)
                touchPictures(key);
        }
    }
    // (As painting the page: what is made beyond the limit goes.)
    trimPictures();
    return waits;
}

QList<MarkdownSource::Placed> MarkdownSource::pageContents(int index) const
{
    QList<Placed> result;
    if (index < 0 || index >= int(m_pages.size()))
        return result;
    const Page &page = m_pages[size_t(index)];
    const auto placedOf = [&](const Row &row, int column, qreal top, qreal height) {
        Placed placed;
        placed.column = column;
        placed.firstLine = row.firstLine;
        placed.lastLine = row.lastLine;
        placed.kind = row.kind;
        placed.top = top / m_scale;
        placed.height = height / m_scale;
        placed.item = row.item;
        placed.group = row.group;
        placed.left = (row.item >= 0 || row.group >= 0 ? row.figureLeft : 0) / m_scale;
        placed.width = ((row.item >= 0 || row.group >= 0) && row.figureWidth > 0 ? row.figureWidth : qFloor(m_columnWidth * m_scale)) / m_scale;
        placed.scale = row.item >= 0 && m_items.at(row.item).kind == Item::Kind::Table ? row.scale : 1;
        return placed;
    };
    for (const Piece &piece : page.pieces) {
        const Row &row = m_rows[size_t(piece.row)];
        Placed placed = placedOf(row, 0, piece.y, piece.yTo - piece.yFrom + (piece.header ? row.headerHeight : 0));
        placed.kind = row.item >= 0 && m_items.at(row.item).kind == Item::Kind::Table ? md::RowKind::Table
                      : row.item >= 0 || row.group >= 0                                 ? md::RowKind::Picture
                                                                                        : md::RowKind::Unbreakable;
        placed.whole = piece.yFrom == 0 && piece.yTo >= row.fullHeight;
        placed.repeatHeader = piece.header;
        placed.left = piece.x / m_scale;
        if (row.group >= 0 || (row.item >= 0 && m_items.at(row.item).kind != Item::Kind::Table))
            placed.left = row.figureLeft / m_scale;
        const std::shared_ptr<const RenderedBlock> b = block(row);
        placed.width = (b ? b->contentWidth() * row.detachedScale : 0) / m_scale;
        if (piece.slice >= 0 && b && b->tableGrid()) {
            // The first column and the slice's.
            const auto &xs = b->tableGrid()->xs;
            const auto [a, e] = row.slices[size_t(piece.slice)];
            placed.width = ((xs[1] - xs[0]) + (xs[size_t(e)] - xs[size_t(a)])) * row.detachedScale / m_scale;
        }
        if (row.group >= 0 || (row.item >= 0 && m_items.at(row.item).kind != Item::Kind::Table))
            placed.width = row.figureWidth / m_scale;
        placed.scale = row.detachedScale;
        result.append(placed);
    }
    qreal noteY = page.notesTop + (page.notes.empty() ? 0 : page.noteRule);
    for (const md::Segment &s : page.notes) {
        const Note &note = m_notes[size_t(s.row)];
        Placed placed;
        placed.footnote = true;
        placed.firstLine = placed.lastLine = note.row >= 0 ? m_rows[size_t(note.row)].firstLine : -1;
        placed.whole = s.yFrom == 0 && s.yTo >= note.height;
        placed.note = s.row;
        placed.noteFrom = s.yFrom / m_scale;
        placed.noteEnds = s.yTo >= note.height;
        placed.top = noteY / m_scale;
        placed.height = (s.yTo - s.yFrom) / m_scale;
        placed.width = m_columnWidth;
        result.append(placed);
        noteY += s.yTo - s.yFrom;
    }
    for (int c = 0; c < int(page.columns.size()); ++c) {
        const md::Column &column = page.columns[size_t(c)];
        qreal y = 0;
        for (const md::Segment &s : column.segments) {
            if (s.part != md::Segment::Part::Row)
                continue;
            const Row &row = m_rows[size_t(s.row)];
            const qreal header = s.repeatHeader ? row.headerHeight : 0;
            const qreal h = s.scaledTo > 0 ? s.scaledTo : s.yTo - s.yFrom;
            if (!row.gap) {
                Placed placed = placedOf(row, c, y, h + header);
                placed.whole = s.yFrom == 0 && s.yTo >= row.height;
                placed.repeatHeader = s.repeatHeader;
                if (s.scaledTo > 0 && row.figureBottom > 0)
                    placed.scale = (s.scaledTo - (row.height - row.figureBottom)) / qreal(row.figureBottom);
                result.append(placed);
                for (const Row::Beside &b : row.beside) {
                    if (!b.block)
                        continue;
                    const Row &text = m_rows[size_t(b.row)];
                    Placed beside;
                    beside.column = c;
                    beside.firstLine = text.firstLine;
                    beside.lastLine = text.lastLine;
                    beside.kind = md::RowKind::Normal;
                    beside.whole = !text.tail;
                    beside.beside = true;
                    beside.top = (y + b.top) / m_scale;
                    beside.height = b.height / m_scale;
                    beside.left = row.besideX / m_scale;
                    beside.width = b.block->contentWidth() / m_scale;
                    result.append(beside);
                }
            }
            y += h + header + s.glue;
        }
        y = m_columnHeight - column.reserved();
        for (const md::Segment &s : column.bottom) {
            Placed placed = placedOf(m_rows[size_t(s.row)], c, y, s.yTo - s.yFrom);
            placed.bottom = true;
            result.append(placed);
            y += s.yTo - s.yFrom;
        }
        if (!column.footnotes.empty())
            y += noteRule();
        for (const md::Segment &s : column.footnotes) {
            Placed placed;
            placed.column = c;
            placed.footnote = true;
            const Note &note = m_notes[size_t(s.row)];
            placed.firstLine = placed.lastLine = note.row >= 0 ? m_rows[size_t(note.row)].firstLine : -1;
            placed.whole = s.yFrom == 0 && s.yTo >= note.height;
            placed.note = s.row;
            placed.noteFrom = s.yFrom / m_scale;
            placed.noteEnds = s.yTo >= note.height;
            placed.top = y / m_scale;
            placed.height = (s.yTo - s.yFrom) / m_scale;
            placed.width = m_columnWidth;
            result.append(placed);
            y += s.yTo - s.yFrom;
        }
    }
    return result;
}

} // namespace vn::print
