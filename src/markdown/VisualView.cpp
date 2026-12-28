#include "VisualView.h"

#include "../PlainText.h"
#include "../Settings.h"
#include "../Theme.h"
#include "BlockSpacing.h"
#include "BlockViewer.h"
#include "DiagramDrawing.h"
#include "FigureBar.h"
#include "ImageViewer.h"
#include "MarkdownModel.h"
#include "MathRenderer.h"
#include "RemoteImages.h"
#include "TableToolbar.h"

#include <set>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QEventLoop>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextStream>
#include <QTimer>
#include <QtMath>
#include <QToolTip>

#include <algorithm>
#include <climits>
#include <functional>
#include <numeric>
#include <string>
#include <string_view>
#include <optional>
#include <utility>

namespace vn {

namespace {

constexpr qreal sideMargin = 26;
constexpr qreal topMargin = 12;
constexpr qreal activeBarInset = 10;
// Render cache budget per view, in KiB (see RenderedBlock::cost).
constexpr int renderCacheKiB = 48 * 1024;
// Renders the view keeps in hand besides the cache (see rendered()): a screen
// shows a few dozen blocks, at most a few hundred. What the last paint showed
// is kept even past the budget (one block alone may be over it), up to a
// hard limit on their number.
constexpr int renderMax = 512;
constexpr int renderKiB = 16 * 1024;
constexpr int renderHardMax = 2 * renderMax;
// Typing goes into the rendering of blocks up to this size (source
// characters and lines): each keystroke renders the block again, which
// takes about 1 ms a KiB for a paragraph. Larger blocks open as source when
// typed into. A long list renders an item at a time (see itemRows): the
// limit is on the item.
constexpr int liveEditChars = 2000;
constexpr int liveEditLines = 40;
// Lists show an item a row from this many items or bytes of HTML on: an
// item renders in about 0.06 ms, a whole list in 0.035 ms an item (16 items:
// 0.55 ms a keystroke), and rows of items lay out only those on screen.
constexpr int itemRowsMinItems = 16;
constexpr int itemRowsMinHtml = 2048;
bool itemRowsEnabled = true; // For tests.

// A figure is no wider than this many characters of body text (and the
// column), and no higher than this part of what the view shows. The bar over
// it shows when it is wider than minFigureBarWidth fitted, and keeps clear of
// the figure's corner by figureBarInset.
constexpr int figureColumns = 70;
// Views that have rendered a block that may have pictures (see the
// destructor).
int picturedViews = 0;
constexpr qreal figureHeightPart = 0.75;
constexpr int figureHeightStep = 16;
constexpr qreal minFigureBarWidth = 120;
constexpr int figureBarInset = 6;

// Pointing at a table's edge: how far the band above (and left of) the table
// reaches out of it and into it, how near a border the quick-insert mark
// shows, and the mark's size and distance from the table.
constexpr qreal tableBandOut = 14;
constexpr qreal tableBandIn = 2;
constexpr qreal insertReach = 6;
constexpr qreal markRadius = 6.5;
constexpr qreal markOffset = 7.5;

// The ASCII a typographic character is typed as (the typographer makes
// these of quotes, dashes and dots).
QChar typedAs(QChar c)
{
    switch (c.unicode()) {
    case 0x201C: // “ ” „
    case 0x201D:
    case 0x201E:
        return u'"';
    case 0x2018: // ‘ ’ ‚
    case 0x2019:
    case 0x201A:
        return u'\'';
    case 0x2013: // – —
    case 0x2014:
        return u'-';
    case 0x2026: // …
        return u'.';
    default:
        return c;
    }
}

// Whether rendered character a can be source character b.
bool sameChar(QChar a, QChar b)
{
    return a == b || (a.isSpace() && b.isSpace()) || typedAs(a) == b;
}

// The extra source characters a typographic character stands for: "--"
// for –, "..." for …
int typedExtra(QChar c)
{
    switch (c.unicode()) {
    case 0x2013:
        return 1;
    case 0x2014:
    case 0x2026:
        return 2;
    default:
        return 0;
    }
}

bool isLineBreak(QChar c)
{
    return c == u'\n' || c == QChar::ParagraphSeparator || c == QChar::LineSeparator;
}

// Whether source[at] is escaped by an odd number of backslashes.
bool escapedAt(const QString &source, int at)
{
    int slashes = 0;
    while (at - slashes > 0 && source.at(at - slashes - 1) == u'\\')
        ++slashes;
    return slashes % 2 == 1;
}

// CommonMark's whitespace: ASCII only (a no-break space is text).
bool asciiSpace(QChar c)
{
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == u'\f' || c == u'\v';
}

// The scans for a picture's end share a budget per walk of the text (some
// 64 steps a source character): hidden text full of openers that never
// close would otherwise scan to the end of the paragraph from each of them.
// Spent, a picture is not found (the walk maps on as before pictures were
// matched); ordinary text never comes near it.
thread_local qsizetype scanBudget = 0;

class ScanBudget
{
public:
    explicit ScanBudget(const QString &source)
        : m_saved(scanBudget)
    {
        scanBudget = 64 * source.size() + 4096;
    }
    ~ScanBudget() { scanBudget = m_saved; }
    ScanBudget(const ScanBudget &) = delete;
    ScanBudget &operator=(const ScanBudget &) = delete;

private:
    qsizetype m_saved;
};

// Takes one step from the budget; false when it is spent.
bool scanStep()
{
    return --scanBudget >= 0;
}

// After the bracketed run that opens at source[at] ('[' or '('), nested
// pairs and escapes skipped, or -1 when it does not close. In parentheses
// (a link's destination and title) a <...> destination and a quoted title
// after whitespace are skipped too.
int closingAfter(const QString &source, int at)
{
    const QChar open = source.at(at);
    const QChar close = open == u'[' ? u']' : u')';
    int depth = 0;
    QChar quote;
    // Whether source[i] is escaped, kept on the way (counting the
    // backslashes before each character again made a long run of them
    // quadratic, outside the budget).
    bool escaped = escapedAt(source, at);
    for (int i = at; i < source.size(); ++i) {
        if (!scanStep())
            return -1;
        const QChar c = source.at(i);
        const bool isEscaped = escaped;
        escaped = !isEscaped && c == u'\\';
        if (isEscaped)
            continue;
        if (!quote.isNull()) {
            if (c == quote)
                quote = QChar();
        } else if (open == u'(' && i == at + 1 && c == u'<') {
            quote = u'>';
        } else if (open == u'(' && (c == u'"' || c == u'\'') && asciiSpace(source.at(i - 1))) {
            quote = c;
        } else if (c == open) {
            ++depth;
        } else if (c == close && --depth == 0) {
            return i + 1;
        }
    }
    return -1;
}

// After the tag that opens at source[at] ('<'), quoted attributes skipped,
// or -1 when it does not close.
int tagEnd(const QString &source, int at)
{
    QChar quote;
    for (int i = at + 1; i < source.size(); ++i) {
        if (!scanStep())
            return -1;
        const QChar c = source.at(i);
        if (!quote.isNull()) {
            if (c == quote)
                quote = QChar();
        } else if (c == u'"' || c == u'\'') {
            quote = c;
        } else if (c == u'>') {
            return i + 1;
        }
    }
    return -1;
}

// After the raw HTML tag or comment that opens at source[at] ('<'), or -1
// when none opens there (an autolink, a lone <). It never shows: nothing in
// its attributes is text or a picture. A tag is CommonMark's: a name of
// ASCII letters, digits and hyphens after < or </, then a space, / or >.
int hiddenHtmlEnd(const QString &source, int at)
{
    if (QStringView(source).mid(at, 4) == QLatin1String("<!--")) {
        const int close = int(source.indexOf(QLatin1String("-->"), at + 4));
        scanBudget -= (close < 0 ? source.size() : close) - at;
        return close < 0 || scanBudget < 0 ? -1 : close + 3;
    }
    const auto letter = [](QChar c) { return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z'); };
    int i = at + 1;
    const bool closing = i < source.size() && source.at(i) == u'/';
    if (closing)
        ++i;
    if (i >= source.size() || !letter(source.at(i)))
        return -1;
    while (i < source.size() && (letter(source.at(i)) || source.at(i).isDigit() || source.at(i) == u'-')) {
        if (!scanStep())
            return -1;
        ++i;
    }
    if (i >= source.size() || !(asciiSpace(source.at(i)) || source.at(i) == u'>' || (!closing && source.at(i) == u'/')))
        return -1;
    return tagEnd(source, at);
}

// A picture in a line of text (inline math, an image, a raw <img>) renders
// as one object replacement character: where the source of one that starts
// at source[at] ends, or -1 when none starts there.
int objectEnd(const QString &source, int at)
{
    const QChar c = source.at(at);
    if (c == u'$' && !escapedAt(source, at)) {
        // As comrak's math_dollars: $$...$$ up to the next $$; $...$ opens
        // before a non-space and closes at the next $ with no backslash
        // before it.
        const bool display = at + 1 < source.size() && source.at(at + 1) == u'$';
        if (display) {
            const int close = int(source.indexOf(QLatin1String("$$"), at + 2));
            scanBudget -= (close < 0 ? source.size() : close) - at;
            return close < 0 || scanBudget < 0 ? -1 : close + 2;
        }
        if (at + 1 >= source.size() || asciiSpace(source.at(at + 1)))
            return -1;
        for (int i = at + 1; i < source.size(); ++i) {
            if (!scanStep())
                return -1;
            if (source.at(i) == u'$' && source.at(i - 1) != u'\\')
                return i + 1;
        }
        return -1;
    }
    if (c == u'!' && at + 1 < source.size() && source.at(at + 1) == u'[' && !escapedAt(source, at)) {
        // ![alt](url "title") or ![alt][ref]; ![alt] alone is a shortcut reference.
        const int alt = closingAfter(source, at + 1);
        if (alt < 0)
            return -1;
        if (alt < source.size() && (source.at(alt) == u'(' || source.at(alt) == u'[')) {
            const int end = closingAfter(source, alt);
            if (end > 0)
                return end;
        }
        return alt;
    }
    if (c == u'<' && QStringView(source).mid(at, 4).compare(QLatin1String("<img"), Qt::CaseInsensitive) == 0)
        return tagEnd(source, at);
    return -1;
}

// Where the source of rendered character c ends, if it starts at source[at];
// else -1. A character is one source character (a typographic one is
// matched with its first), a picture its whole source.
int matchEnd(QChar c, const QString &source, int at)
{
    if (c == QChar::ObjectReplacementCharacter) {
        const int end = objectEnd(source, at);
        if (end >= 0)
            return end;
        // (One typed into the source as it is.)
    }
    return sameChar(c, source.at(at)) ? at + 1 : -1;
}

// Where the walk goes on after source[at], which rendered character c did
// not match: past what never shows, so nothing in it is taken for c. That
// is a raw HTML tag or comment (a $...$ in an attribute is not math), and
// while a picture waits, a link's destination and title or its reference
// label.
int skipHidden(QChar c, const QString &source, int at)
{
    if (c == QChar::ObjectReplacementCharacter && source.at(at) == u']' && at + 1 < source.size()
        && (source.at(at + 1) == u'(' || source.at(at + 1) == u'[') && !escapedAt(source, at)) {
        const int end = closingAfter(source, at + 1);
        if (end > 0)
            return end - 1;
    }
    if (source.at(at) == u'<' && !escapedAt(source, at)) {
        const int end = hiddenHtmlEnd(source, at);
        if (end > 0)
            return end - 1;
    }
    return at;
}

// How much of a note box's source (core::Block::note) its label stands for:
// up to the end of its `> [!NOTE]` line, which is not in its rendered text;
// 0 for any other block. (As note_of in core/src/render.rs takes them.)
int noteLead(const QString &rendered, const QString &source)
{
    int i = 0;
    while (i < source.size() && source.at(i) == u' ')
        ++i;
    if (i >= source.size() || source.at(i) != u'>')
        return 0;
    static const QRegularExpression label(
        QStringLiteral("^(?: {0,3}>[ \\t]*\\n)* {0,3}>[ \\t]*\\\\?\\[!(?:note|tip|important|warning|caution)\\\\?\\]"
                       "[ \\t]*\\\\?\\n(?=[\\s>]*[^\\s>])"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = label.match(source);
    if (!match.hasMatch())
        return 0;
    // A quote with only a comment after the line shows the line itself.
    static const QRegularExpression shown(QStringLiteral("^\\[!(?:note|tip|important|warning|caution)\\]\\s*$"),
                                          QRegularExpression::CaseInsensitiveOption);
    return shown.match(rendered).hasMatch() ? 0 : int(match.capturedLength());
}

// The source span [start, end) rendered character `index` was matched with
// (as sourceOffsetFor matches them), or {-1, -1}.
std::pair<int, int> spanOf(const QString &rendered, const QString &source, int index)
{
    const ScanBudget budget(source);
    int r = 0;
    for (int s = noteLead(rendered, source); s < source.size() && r <= index; ++s) {
        const int end = matchEnd(rendered.at(r), source, s);
        if (end < 0) {
            s = skipHidden(rendered.at(r), source, s);
            continue;
        }
        if (r == index)
            return {s, end};
        ++r;
        s = end - 1;
    }
    return {-1, -1};
}

// The source index of the character rendered character `index` was matched
// with (as sourceOffsetFor matches them), or -1.
int matchOf(const QString &rendered, const QString &source, int index)
{
    return spanOf(rendered, source, index).first;
}

// Where the line break after a list item's rendered text is in its source
// (the whole list's text has one there): what sourceOffsetFor matches it with.
int itemBreak(const QString &rendered, const QString &source)
{
    const int at = matchOf(rendered + u'\n', source, int(rendered.size()));
    return at >= 0 ? at : int(source.size());
}

// Text with whitespace dropped and typographic characters as typed, to
// compare a render with what was expected of it.
QString comparable(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c.isSpace() || isLineBreak(c))
            continue;
        const QChar typed = typedAs(c);
        out += typed;
        for (int i = 0; i < typedExtra(c); ++i)
            out += typed;
    }
    return out;
}

// Characters Markdown would read as syntax anywhere, typed into rendered
// text: inserted with a backslash so they show as typed.
bool escapedAnywhere(QChar c, bool math)
{
    switch (c.unicode()) {
    case '*':
    case '_':
    case '#':
    case '`':
    case '[':
    case ']':
    case '<':
    case '|':
    case '\\':
    case '~':
        return true;
    case '$':
        return math;
    default:
        return false;
    }
}

// `typed` escaped for insertion into a source line after `before` (the
// line's text up to the insertion point); contentStart is where the line's
// text starts (after indentation, list and quote markers).
QString escapeTyped(const QString &typed, const QString &before, int contentStart, bool math)
{
    QString out;
    // What the line holds from its content start, as it grows.
    QString content = before.mid(qMin(contentStart, int(before.size())));
    for (const QChar c : typed) {
        bool escape = escapedAnywhere(c, math);
        const bool atStart = content.trimmed().isEmpty();
        if (atStart && (c == u'-' || c == u'+' || c == u'>' || c == u'='))
            escape = true;
        // "1." or "1)" at the start of a line starts a list.
        if ((c == u'.' || c == u')') && !content.isEmpty()) {
            const QString t = content.trimmed();
            escape = escape || (!t.isEmpty() && std::all_of(t.cbegin(), t.cend(), [](QChar d) { return d.isDigit(); }));
        }
        if (escape)
            out += u'\\';
        out += c;
        content += c;
    }
    return out;
}

bool isBlank(const QString &line)
{
    return line.trimmed().isEmpty();
}

// Where a line's text starts: after indentation, quote and list markers.
int contentStartOf(const QString &line)
{
    const md::ListLine item = md::parseListLine(line);
    if (item.valid)
        return item.contentStart;
    int i = 0;
    while (i < line.size() && line.at(i).isSpace())
        ++i;
    return i;
}

// Whether a block is Markdown text: a paragraph, heading, list or quote
// written in Markdown, not in HTML.
bool isTextual(const core::Block &block, const QString &source)
{
    if (block.kind != core::BlockKind::Html)
        return false;
    for (const QChar c : source) {
        if (c == u'<')
            return false;
        if (!c.isSpace())
            break;
    }
    const std::string_view html(block.html.data(), block.html.size());
    const auto starts = [&](std::string_view prefix) { return html.substr(0, prefix.size()) == prefix; };
    return starts("<p") || starts("<ul") || starts("<ol") || starts("<blockquote")
           || (html.size() > 2 && starts("<h") && html[2] >= '1' && html[2] <= '6');
}

// An algorithm's number depends on the blocks before it, not on its source:
// its HTML (which has the number) is part of its render's key.
QString algorithmKey(const core::Block &block)
{
    if (!folding::isPseudocode(block))
        return QString();
    return QStringLiteral("|alg:%1").arg(qHash(QByteArrayView(block.html.data(), qsizetype(block.html.size()))));
}

// A block of this kind collapses to a chip.
bool isCollapsible(folding::FoldKind kind)
{
    using folding::FoldKind;
    return kind == FoldKind::Table || kind == FoldKind::Figure || kind == FoldKind::Equation
           || kind == FoldKind::Code;
}

// The pointer over a column's top edge (an arrow down) or a row's left edge
// (an arrow right); Qt has no such cursors. Made once for each pixel ratio.
QCursor edgeArrowCursor(bool down, qreal ratio)
{
    static QHash<int, QCursor> cursors;
    const int key = int(ratio * 100) * 2 + (down ? 1 : 0);
    if (const auto found = cursors.constFind(key); found != cursors.cend())
        return *found;
    constexpr int size = 24;
    QPixmap pixmap(QSize(size, size) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainterPath arrow;
    arrow.moveTo(9, 2);
    arrow.lineTo(15, 2);
    arrow.lineTo(15, 12);
    arrow.lineTo(20, 12);
    arrow.lineTo(12, 22);
    arrow.lineTo(4, 12);
    arrow.lineTo(9, 12);
    arrow.closeSubpath();
    if (!down)
        arrow = QTransform(0, 1, 1, 0, 0, 0).map(arrow); // The same, turned to the right.
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Qt::white, 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(arrow);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::black);
    p.drawPath(arrow);
    p.end();
    return QCursor(pixmap, down ? 12 : 22, down ? 22 : 12);
}

bool startsWith(std::string_view text, size_t at, std::string_view prefix)
{
    return at <= text.size() && text.substr(at, prefix.size()) == prefix;
}

// The number written at `at` (digits), or -1.
int numberAt(std::string_view text, size_t at)
{
    int n = 0;
    size_t i = at;
    for (; i < text.size() && i < at + 9 && text[i] >= '0' && text[i] <= '9'; ++i)
        n = n * 10 + (text[i] - '0');
    return i > at ? n : -1;
}

// Whether an item of a list (the HTML after its <li> and line anchor)
// starts with something Qt puts on the item's first line: text, inline
// markup, a paragraph or heading with some, a one-line code block. Qt drops
// an empty item, starts an item that opens with a list without a marker and
// numbers each line of a code block that opens one (see
// RenderedBlock::isRegularItem): such a list shows whole.
bool startsRegularly(std::string_view s)
{
    for (int steps = 0; steps < 16; ++steps) {
        if (s.empty() || startsWith(s, 0, "</"))
            return false;
        if (s[0] != '<')
            return true;
        if (startsWith(s, 0, "<a name=\"")) {
            const size_t end = s.find("</a>");
            if (end == std::string_view::npos)
                return false;
            s.remove_prefix(end + 4);
            continue;
        }
        if (startsWith(s, 0, "<p>") || startsWith(s, 0, "<p ") || startsWith(s, 0, "<blockquote>")
            || (s.size() > 3 && startsWith(s, 0, "<h") && s[2] >= '1' && s[2] <= '6' && s[3] == '>')) {
            s.remove_prefix(s.find('>') + 1);
            continue;
        }
        if (startsWith(s, 0, "<pre>")) {
            const size_t end = s.find("</pre>");
            return end != std::string_view::npos && end > 5 && s.substr(5, end - 5).find('\n') == std::string_view::npos;
        }
        for (const std::string_view tag : {"<a ", "<strong>", "<em>", "<s>", "<code>", "<img ", "<sup>", "<br", "<hr"}) {
            if (startsWith(s, 0, tag))
                return true;
        }
        return false;
    }
    return false;
}

// Tags the core writes in a list (render.rs), and those of them without an
// end tag. Raw HTML with any other tag, or with these out of balance in an
// item, keeps its list whole.
bool isListTag(std::string_view name)
{
    static constexpr std::string_view names[] = {"ul", "ol", "li", "p", "h1", "h2", "h3", "h4", "h5", "h6",
                                                  "em", "strong", "s", "code", "a", "img", "sup", "br",
                                                  "pre", "blockquote", "hr"};
    return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

bool isVoidTag(std::string_view name)
{
    return name == "br" || name == "img" || name == "hr";
}

// Span `s` of the model: none for -1 (a gap row), or one it no longer has.
const MarkdownModel::Span *spanOf(MarkdownModel &model, int s)
{
    const auto &spans = model.spans();
    return s >= 0 && size_t(s) < spans.size() ? &spans[size_t(s)] : nullptr;
}

} // namespace

// The top-level items of a list's HTML (core/src/render.rs writes
// <ul>/<ol start="N">, then <li> items, each but the first starting with
// the anchor of its line), for showing them one by one.
struct VisualView::ListItems
{
    bool ok = false;
    bool ordered = false;
    int start = 1;
    struct Item
    {
        int from = 0; // <li>...</li> in the HTML.
        int to = 0;
        int line = 0; // First source line, from the block's.
        bool task = false;
    };
    std::vector<Item> items;
    std::vector<int> plainBefore; // Items before item i that are not tasks (one more than items).

    static ListItems split(std::string_view html)
    {
        ListItems result;
        if (!startsWith(html, 0, "<ul") && !startsWith(html, 0, "<ol"))
            return {};
        result.ordered = html[1] == 'o';
        const size_t openEnd = html.find('>');
        if (openEnd == std::string_view::npos)
            return {};
        if (result.ordered) {
            const std::string_view open = html.substr(0, openEnd);
            const size_t at = open.find("start=\"");
            if (at != std::string_view::npos)
                result.start = numberAt(open, at + 7);
            if (result.start < 0)
                return {};
        }
        std::vector<std::string_view> open{html.substr(1, 2)};
        size_t i = openEnd + 1;
        size_t itemFrom = 0;
        while (i < html.size()) {
            const size_t lt = html.find('<', i);
            if (lt == std::string_view::npos)
                return {};
            // Between items: nothing (the core writes no white space there).
            if (open.size() == 1 && lt != i)
                return {};
            size_t j = lt + 1;
            const bool closing = j < html.size() && html[j] == '/';
            if (closing)
                ++j;
            const size_t nameStart = j;
            while (j < html.size() && ((html[j] >= 'a' && html[j] <= 'z') || (html[j] >= '0' && html[j] <= '9')))
                ++j;
            const std::string_view name = html.substr(nameStart, j - nameStart);
            const size_t gt = html.find('>', j);
            if (name.empty() || gt == std::string_view::npos || !isListTag(name))
                return {};
            if (closing) {
                if (open.back() != name)
                    return {};
                open.pop_back();
                if (open.empty()) {
                    // The list's end: the end of the block.
                    if (gt + 1 != html.size() || result.items.empty())
                        return {};
                    result.plainBefore.resize(result.items.size() + 1);
                    for (size_t k = 0; k < result.items.size(); ++k)
                        result.plainBefore[k + 1] = result.plainBefore[k] + !result.items[k].task;
                    result.ok = true;
                    return result;
                }
                if (open.size() == 1) {
                    // An item ends: its line, task box and first content.
                    Item item;
                    item.from = int(itemFrom);
                    item.to = int(gt + 1);
                    std::string_view content = html.substr(itemFrom + 4, gt + 1 - 5 - (itemFrom + 4));
                    static constexpr std::string_view anchor = "<a name=\"vn-line:";
                    if (startsWith(content, 0, anchor)) {
                        item.line = numberAt(content, anchor.size());
                        const size_t end = content.find("</a>");
                        if (item.line <= 0 || end == std::string_view::npos)
                            return {};
                        content.remove_prefix(end + 4);
                    }
                    // Lines rise from item to item (the first is the block's).
                    if (result.items.empty() ? item.line != 0 : item.line <= result.items.back().line)
                        return {};
                    item.task = startsWith(content, 0, "<a class=\"task\"");
                    // (An empty item renders as an empty line with its marker
                    // where Qt would drop it: see RenderedBlock::createItem.)
                    if (!content.empty() && !startsRegularly(content))
                        return {};
                    result.items.push_back(item);
                }
            } else if (!isVoidTag(name) && html[gt - 1] != '/') {
                if (open.size() == 1) {
                    if (!startsWith(html, lt, "<li>"))
                        return {};
                    itemFrom = lt;
                }
                open.push_back(name);
            } else if (open.size() == 1) {
                return {};
            }
            i = gt + 1;
        }
        return {};
    }

    // The HTML of an item alone, as RenderedBlock::createItem takes it: the
    // lines its anchors and task boxes name made relative to its first line
    // (taskBase: the line the HTML's boxes count from, the item's included),
    // its math numbered from 0 (*math gets the TeX of each), so that an item
    // renders the same wherever it is.
    static QString itemHtml(std::string_view html, const Item &item, int taskBase, bool ordered,
                            const std::function<QString(int)> &mathOf, QStringList *math)
    {
        const std::string_view text = html.substr(item.from, item.to - item.from);
        std::string out;
        out.reserve(text.size() + 16);
        out += ordered ? "<ol>" : "<ul>";
        size_t at = 0;
        for (size_t found = text.find("vn-"); found != std::string_view::npos; found = text.find("vn-", found + 3)) {
            static constexpr std::string_view line = "<a name=\"vn-line:";
            static constexpr std::string_view task = "href=\"vn-task:";
            static constexpr std::string_view mathInline = "src=\"vn-math:";
            static constexpr std::string_view mathDisplay = "src=\"vn-math-display:";
            // Which of the four, and where its number is.
            std::string_view prefix;
            for (const std::string_view p : {line, task, mathInline, mathDisplay}) {
                const size_t vn = p.find("vn-");
                if (found >= vn && startsWith(text, found - vn, p)) {
                    prefix = p;
                    break;
                }
            }
            if (prefix.empty())
                continue;
            const size_t tagStart = found - prefix.find("vn-");
            const size_t numberStart = tagStart + prefix.size();
            const int n = numberAt(text, numberStart);
            if (n < 0)
                continue;
            size_t numberEnd = numberStart;
            while (numberEnd < text.size() && text[numberEnd] >= '0' && text[numberEnd] <= '9')
                ++numberEnd;
            if (prefix == line) {
                const int relative = n - item.line;
                if (relative <= 0) {
                    // The item's own first line: none, as in a parse of the item alone.
                    const size_t end = text.find("</a>", numberEnd);
                    if (end == std::string_view::npos)
                        continue;
                    out.append(text.substr(at, tagStart - at));
                    at = end + 4;
                    found = at - 3;
                    continue;
                }
                out.append(text.substr(at, numberStart - at));
                out += std::to_string(relative);
            } else if (prefix == task) {
                out.append(text.substr(at, numberStart - at));
                out += std::to_string(n - taskBase);
            } else {
                out.append(text.substr(at, numberStart - at));
                out += std::to_string(math->size());
                math->append(mathOf(n));
            }
            at = numberEnd;
            found = at - 3;
        }
        out.append(text.substr(at));
        out += ordered ? "</ol>" : "</ul>";
        return QString::fromUtf8(out.data(), qsizetype(out.size()));
    }
};

namespace {

// The marker of a list item line, to compare items: its indentation, and
// its bullet or the delimiter of its number.
struct MarkerKind
{
    bool valid = false;
    int indent = 0;
    QChar marker;
    bool operator==(const MarkerKind &other) const = default;
};

MarkerKind markerKind(const QString &line)
{
    const md::ListLine item = md::parseListLine(line);
    if (!item.valid || item.isQuote || !item.lead.trimmed().isEmpty())
        return {};
    return {true, int(item.lead.size()), item.ordered ? item.delimiter : item.marker.at(0)};
}

} // namespace

int caretSourceOffset(const QString &rendered, const QString &source, int k)
{
    const int n = int(rendered.size());
    if (n == 0)
        return int(source.size());
    if (k <= 0) {
        const int m = matchOf(rendered, source, 0);
        return m >= 0 ? m : int(source.size());
    }
    k = qMin(k, n);
    const auto [before, beforeEnd] = spanOf(rendered, source, k - 1);
    if (before < 0)
        return int(source.size());
    // After a line or paragraph break (a source line break, rendered as one
    // or as a space): before the next character, past the next line's markers.
    if (k < n && (isLineBreak(rendered.at(k - 1)) || source.at(before) == u'\n')) {
        const int m = matchOf(rendered, source, k);
        if (m >= 0)
            return m;
    }
    int after = beforeEnd;
    const QChar typed = typedAs(rendered.at(k - 1));
    for (int i = 0; i < typedExtra(rendered.at(k - 1)) && after < source.size() && source.at(after) == typed; ++i)
        ++after;
    return after;
}

int sourceOffsetFor(const QString &renderedPrefix, const QString &source)
{
    const ScanBudget budget(source);
    int r = 0;
    for (int s = noteLead(renderedPrefix, source); s < source.size(); ++s) {
        if (r >= renderedPrefix.size())
            return s;
        const int end = matchEnd(renderedPrefix.at(r), source, s);
        if (end < 0) {
            s = skipHidden(renderedPrefix.at(r), source, s);
            continue;
        }
        ++r;
        s = end - 1;
    }
    return int(source.size());
}

int renderedOffsetFor(const QString &rendered, const QString &source, int sourceOffset)
{
    const ScanBudget budget(source);
    int r = 0;
    const int end = qMin(sourceOffset, int(source.size()));
    for (int s = noteLead(rendered, source); s < end && r < rendered.size(); ++s) {
        const int matched = matchEnd(rendered.at(r), source, s);
        if (matched < 0) {
            s = skipHidden(rendered.at(r), source, s);
            continue;
        }
        ++r;
        s = matched - 1;
    }
    return r;
}

// The pictures kept for later renders (up to some hundred megabytes) go
// when the last view that showed any does: a document of big pictures,
// closed, kept them for the rest of the session.
VisualView::~VisualView()
{
    delete m_peek;
    // A cell's box still open: it loses the focus as it is deleted, after all
    // that is this class's own is gone.
    if (m_cellEditor)
        m_cellEditor->disconnect(this);
    if (m_showsPictures && --picturedViews == 0)
        RenderedBlock::releasePictureCaches();
}

VisualView::VisualView(MarkdownModel *model, QWidget *parent)
    : TextView(model->document(), parent)
    , m_model(model)
    , m_cache(renderCacheKiB)
{
    setLineNumbersVisible(false);
    // The edited block has its own shading instead.
    setHighlightCurrentLine(false);
    // A table in source form is realigned when the caret leaves it.
    setRealignTablesOnLeave(true);
    setTextMargins(sideMargin, sideMargin, topMargin);
    // Source lines in this view (a block opened for editing) are spaced by the
    // Markdown setting: the editor's spacing never reaches here.
    setLineSpacing(Settings::instance().value(key::textLineHeight).toDouble());
    viewport()->setMouseTracking(true);
    connect(this, &TextView::scrolled, this, &VisualView::scheduleToolbarUpdate);
    // (The mark of the quick insert is kept in viewport coordinates.)
    connect(this, &TextView::scrolled, this, &VisualView::clearTableHover);
    connect(this, &TextView::scrolled, this, &VisualView::hideFigureBar);
    connect(this, &TextView::scrolled, this, &VisualView::hidePeek);
    // What is under a pointer that did not move.
    connect(this, &TextView::scrolled, this, [this] {
        const QPoint point = underMouse() ? viewport()->mapFromGlobal(QCursor::pos()) : QPoint(-1, -1);
        updateHover(point);
        hideCodeBar();
        updateCodeBar(point);
    });
    connect(model, &MarkdownModel::optionsChanged, this, [this] {
        ++m_readLayoutSerial; // (The text font may be another.)
        updateScrollMargins();
        setLineSpacing(Settings::instance().value(key::textLineHeight).toDouble());
        clearRenderCache();
        relayout();
    });
    // Rendered blocks have the theme's colours baked in.
    connect(&theme::notifier(), &theme::Notifier::changed, this, [this] {
        clearRenderCache();
        relayout();
    });
    // Typing settled: one visible view asks for the reparse (off the GUI
    // thread for a large document), every view then rebuilds its rows
    // (hidden ones when shown).
    connect(model, &MarkdownModel::reparseDue, this, [this] {
        if (isVisible())
            m_model->flushInBackground();
    });
    connect(model, &MarkdownModel::reparsed, this, [this] {
        if (m_rareBanner && !m_rareBanner->isHidden()) {
            resetRareBanner();
            clearRenderCache();
        }
        // Every block is parsed now: what was live renders from the parse.
        m_liveStart = QTextCursor();
        m_liveEnd = QTextCursor();
        m_editRanges.clear();
        m_editsKnown = true;
        m_editsGeneration = m_model->parseGeneration();
        m_editLines = document()->blockCount();
        relayout();
        keepFollowing();
    });
    // Before the views hear of it (DocumentLayout::changed comes after).
    connect(document(), &QTextDocument::contentsChange, this, &VisualView::noteEdit);
    // Edits made before this view was: only a parse tells which lines they were.
    m_editLines = document()->blockCount();
    m_editsGeneration = model->parseGeneration();
    m_editsKnown = !model->hasPendingEdits();
    readJustifySetting();
    m_together = togetherFrom(Settings::instance().value(key::picturesTogether).toString()).value_or(PicturesTogether::SideBySide);
    connect(model, &MarkdownModel::reparsed, this, &VisualView::updateRemoteBanner);
    connect(&DiagramNotifier::instance(), &DiagramNotifier::ready, this, &VisualView::asyncRenderReady);
    connect(&RemoteImages::instance(), &RemoteImages::ready, this, &VisualView::asyncRenderReady);
    connect(model, &MarkdownModel::rareImageBlocked, this, &VisualView::showRareBanner, Qt::QueuedConnection);
    connect(model, &MarkdownModel::rareConsentChanged, this, [this] {
        resetRareBanner();
        clearRenderCache();
        relayout();
    });
    connect(&math::Notifier::instance(), &math::Notifier::ready, this, &VisualView::asyncMathReady);
    // Pictures are only requested once the user agreed (the bar asks).
    connect(model, &MarkdownModel::remoteConsentChanged, this, [this] {
        clearRenderCache();
        relayout();
        updateRemoteBanner();
    });
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString &changedKey) {
        if (changedKey == QLatin1String(key::readKeptLines)) {
            if (m_readFlow)
                m_readFlow->setKeptLines(Settings::instance().number(key::readKeptLines));
            return;
        }
        if (changedKey == QLatin1String(key::justifyText)) {
            const justify::Mode before = justifyMode();
            readJustifySetting();
            if (justifyMode() != before)
                relayout();
            return;
        }
        if (changedKey == QLatin1String(key::picturesTogether))
            return togetherChanged();
        if (changedKey == QLatin1String(key::enlargePictures))
            return hidePeek();
        if (changedKey == QLatin1String(key::rareImages))
            resetRareBanner();
        else if (changedKey != QLatin1String(key::remoteImages))
            return;
        clearRenderCache();
        relayout();
        updateRemoteBanner();
    });
    setReadingLayouts(new ReadingLayouts(this)); // (Until it is given its document's.)
    // Rows are built when the view is first shown (see showEvent).
}

void VisualView::setBaseDirectory(const QString &directory)
{
    if (m_baseDirectory == directory)
        return;
    m_baseDirectory = directory;
    clearRenderCache();
    relayout();
}

void VisualView::clearRenderCache()
{
    m_contextValid = false;
    m_itemMemo.clear();
    m_liveParses.clear(); // (Of the options before.)
    m_cache.clear();
    m_pendingKeys.clear();
    m_pendingMathToRenderKeys.clear();
    m_blockRenderKeys.clear();
    m_blockKeysGeneration = -1;
    resetRenders();
}

void VisualView::resetRenders()
{
    // (Stand-ins of what is still coming hold its drawing wanted: those of
    // blocks no longer there would keep it going for nothing. Blocks still
    // there are asked for again, at once, which keeps theirs.)
    dropPendingRenders();
    dropPendingMathRenders();
    m_renders.clear();
    m_renderKeys.clear();
    m_renderOrder.clear();
    m_renderKiB = 0;
}

// A new width or font size (and nothing else new): the renders at hand are
// laid out again at it where that is all it changes (RenderedBlock::reflow),
// which takes a fraction of making them, and filed in the cache under their
// new key; the others are made again when asked for. (Renders the cache has
// at the old width stay there for it.)
void VisualView::reflowRenders()
{
    const RenderContext &ctx = renderContext();
    RenderContext before = ctx;
    before.width = m_rendersWidth;
    before.font = m_rendersFont;
    before.codeFont = m_rendersCodeFont;
    before.figureWidth = qMin(before.width, figureColumns * QFontMetricsF(before.font).averageCharWidth());
    m_renderKeys.clear();
    std::erase_if(m_renderOrder, [&](int line) {
        const auto it = m_renders.find(line);
        if (it == m_renders.end())
            return true;
        Render &memo = it->second;
        const QString oldBase = renderKey(before, memo.kind, memo.source);
        bool kept = memo.key.startsWith(oldBase);
        if (kept) {
            const QString key = renderKey(ctx, memo.kind, memo.source) + QStringView(memo.key).mid(oldBase.size());
            if (const Render *made = m_cache.object(key); made && made->source == memo.source && made->html == memo.html) {
                const quint64 used = memo.used;
                m_renderKiB += made->cost - memo.cost;
                const int joinedLines = memo.joinedLines;
                memo = *made;
                memo.used = used;
                memo.joinedLines = joinedLines;
            } else if (memo.block->reflow(ctx)) {
                if (const Render *old = m_cache.object(memo.key); old && old->block == memo.block)
                    m_cache.remove(memo.key);
                memo.key = key;
                m_cache.insert(key, new Render(memo), memo.cost);
                // A diagram's stand-in, still waiting, is dropped by its new
                // key when the diagram is in; under the old one alone the
                // cache would hand it out for good.
                if (memo.block->isPending())
                    trackPending(key, memo.block);
            } else {
                kept = false;
            }
        }
        if (!kept) {
            m_renderKiB -= memo.cost;
            m_renders.erase(it);
        }
        return !kept;
    });
}

void VisualView::trackPending(const QString &key, const std::shared_ptr<RenderedBlock> &block)
{
    if (!block)
        return;
    if (block->hasPendingOther())
        m_pendingKeys.insert(key);
    if (block->hasPendingMath()) {
        for (const QString &mathKey : block->pendingMathKeys())
            m_pendingMathToRenderKeys[mathKey].insert(key);
    }
}

void VisualView::dropPendingRenders()
{
    for (const QString &key : std::as_const(m_pendingKeys))
        m_cache.remove(key);
    m_pendingKeys.clear();
    std::erase_if(m_itemMemo, [](const auto &entry) { return entry.second.block->hasPendingOther(); });
}

void VisualView::dropPendingMathRenders()
{
    QSet<QString> renderKeys;
    for (auto it = m_pendingMathToRenderKeys.cbegin(); it != m_pendingMathToRenderKeys.cend(); ++it) {
        for (const QString &key : it.value())
            renderKeys.insert(key);
    }
    for (const QString &key : std::as_const(renderKeys))
        m_cache.remove(key);
    m_pendingMathToRenderKeys.clear();
    std::erase_if(m_itemMemo, [](const auto &entry) { return entry.second.block->hasPendingMath(); });
}

bool VisualView::renderOrderIsSound() const
{
    std::set<int> seen;
    for (const int line : m_renderOrder) {
        if (!seen.insert(line).second)
            return false;
    }
    return true;
}

void VisualView::asyncRenderReady()
{
    // (The pictures of a group are read when they are drawn.)
    if (std::exchange(m_awaitsPictures, false))
        viewport()->update();
    pictureReady();
    // Drop the source stand-ins of diagrams and the blocks with pictures on
    // their way so they render again, now with the results.
    if (m_pendingKeys.isEmpty())
        return;
    dropPendingRenders();
    std::erase_if(m_renderOrder, [this](int line) {
        const auto it = m_renders.find(line);
        if (it == m_renders.end())
            return true;
        if (!it->second.block->hasPendingOther())
            return false;
        m_renderKiB -= it->second.cost;
        m_renders.erase(it);
        return true;
    });
    relayout();
    keepFollowing();
}

void VisualView::asyncMathReady(const QStringList &mathKeys)
{
    if (m_pendingMathToRenderKeys.isEmpty() || mathKeys.isEmpty())
        return;
    QSet<QString> affectedRenderKeys;
    const QSet<QString> readySet(mathKeys.cbegin(), mathKeys.cend());
    for (const QString &mk : std::as_const(readySet)) {
        const auto it = m_pendingMathToRenderKeys.find(mk);
        if (it == m_pendingMathToRenderKeys.end())
            continue;
        for (const QString &rk : std::as_const(it.value()))
            affectedRenderKeys.insert(rk);
        m_pendingMathToRenderKeys.erase(it);
    }
    if (affectedRenderKeys.isEmpty())
        return;
    for (auto it = m_pendingMathToRenderKeys.begin(); it != m_pendingMathToRenderKeys.end();) {
        for (const QString &rk : std::as_const(affectedRenderKeys))
            it.value().remove(rk);
        if (it.value().isEmpty())
            it = m_pendingMathToRenderKeys.erase(it);
        else
            ++it;
    }
    for (const QString &rk : std::as_const(affectedRenderKeys)) {
        m_cache.remove(rk);
        m_pendingKeys.remove(rk);
    }
    std::erase_if(m_itemMemo, [&](const auto &entry) {
        if (!entry.second.block->hasPendingMath())
            return false;
        for (const QString &mk : entry.second.block->pendingMathKeys()) {
            if (readySet.contains(mk))
                return true;
        }
        return false;
    });
    std::erase_if(m_renderOrder, [&](int line) {
        const auto it = m_renders.find(line);
        if (it == m_renders.end())
            return true;
        bool affected = affectedRenderKeys.contains(it->second.key);
        if (!affected && it->second.block->hasPendingMath()) {
            for (const QString &mk : it->second.block->pendingMathKeys()) {
                if (readySet.contains(mk)) {
                    affected = true;
                    break;
                }
            }
        }
        if (!affected)
            return false;
        m_renderKiB -= it->second.cost;
        m_renders.erase(it);
        return true;
    });
    refreshRenderedHeights();
    keepFollowing();
}

bool VisualView::waitForMath(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    if (rowsMatchModel())
        refreshScrollBars();
    while (hasPendingMath() && timer.elapsed() < timeoutMs) {
        QEventLoop loop;
        QTimer step;
        step.setSingleShot(true);
        connect(&step, &QTimer::timeout, &loop, &QEventLoop::quit);
        connect(&math::Notifier::instance(), &math::Notifier::ready, &loop, &QEventLoop::quit);
        connect(&math::Notifier::instance(), &math::Notifier::settled, &loop, &QEventLoop::quit);
        const int left = qMax(1, int(timeoutMs - timer.elapsed()));
        step.start(qMin(50, left));
        loop.exec(QEventLoop::ExcludeUserInputEvents);
        if (rowsMatchModel())
            refreshScrollBars();
        if (isVisible())
            viewport()->repaint();
    }
    return !hasPendingMath();
}

void VisualView::setHighlightActiveBlock(bool on)
{
    m_highlightActiveBlock = on;
    viewport()->update();
}

// ---------------------------------------------------------------------------
// Rows

void VisualView::noteEdit(int from, int removed, int added)
{
    trackReadAnchor(from, removed, added);
    hideCodeBar();
    hidePeek();
    // As MarkdownModel::documentChanged: lines [first, oldLast] became
    // [first, lastNew].
    QTextDocument *doc = document();
    const int count = doc->blockCount();
    const int delta = count - m_editLines;
    m_editLines = count;
    if (delta != 0 && !m_wideOffsets.empty()) {
        // Wide blocks after the edit stay slid as they are.
        const int line = doc->findBlock(from).blockNumber();
        std::unordered_map<int, qreal> moved;
        for (const auto &[first, offset] : m_wideOffsets) {
            if (first <= line || first + delta > line)
                moved[first <= line ? first : first + delta] = offset;
        }
        m_wideOffsets = std::move(moved);
    }
    // A parse since (some parse silently): the edits before it are in it.
    if (m_editsGeneration != m_model->parseGeneration()) {
        m_editsGeneration = m_model->parseGeneration();
        m_editRanges.clear();
        m_editsKnown = true;
    }
    if (!m_editsKnown)
        return;
    const int first = qMax(0, doc->findBlock(from).blockNumber());
    const int endPos = qBound(0, from + added, doc->characterCount() - 1);
    const int lastNew = qMax(first, doc->findBlock(endPos).blockNumber());
    const int oldLast = lastNew - delta; // Of the lines before this edit.
    if (oldLast < first) {
        m_editsKnown = false;
        m_editRanges.clear();
        return;
    }
    // The ranges it overlaps (where they are before this edit) become one
    // with it.
    std::vector<EditRange> ranges;
    ranges.reserve(m_editRanges.size() + 1);
    int shift = 0;  // Lines added by the ranges before it.
    int merged = 0; // ... by those it overlaps.
    int unionFirst = first;
    int unionLast = oldLast;
    bool placed = false;
    const auto place = [&] {
        ranges.push_back({unionFirst - shift, unionLast - shift - merged, unionLast + delta - unionFirst + 1});
        placed = true;
    };
    for (const EditRange &r : m_editRanges) {
        const int rangeFirst = r.first + shift + merged;
        const int rangeLast = rangeFirst + r.lines - 1;
        if (rangeLast < first) {
            ranges.push_back(r);
            shift += r.delta();
        } else if (rangeFirst > oldLast) {
            if (!placed)
                place();
            ranges.push_back(r);
        } else {
            unionFirst = qMin(unionFirst, rangeFirst);
            unionLast = qMax(unionLast, rangeLast);
            merged += r.delta();
        }
    }
    if (!placed)
        place();
    m_editRanges = std::move(ranges);
    // Edits all over: the lists edited are parsed again whole.
    if (m_editRanges.size() > 64) {
        m_editsKnown = false;
        m_editRanges.clear();
    }
}

void VisualView::rowsMayHaveChanged()
{
    // Heights may have changed: read mode fills its screen again.
    invalidateReadChips();
    m_readDirty = true;
    scheduleToolbarUpdate();
    // An edit ends the selection of cells, and moves what the mark pointed at.
    clearTableHover();
    if (m_tableSel.active && m_tableSel.revision != document()->revision())
        clearTableSelection();
    // A hidden view (Source mode) waits until it is shown, so edits don't
    // re-parse the document for nothing.
    if (!isVisible()) {
        m_rowsStale = true;
        return;
    }
    rebuildRows();
}

void VisualView::showEvent(QShowEvent *event)
{
    TextView::showEvent(event);
    m_hasFocus = hasFocus();
    scheduleToolbarUpdate();
    // Edits made while hidden are parsed once now rather than shown stale,
    // but a large document with nothing usable parsed is parsed on a worker
    // (its source shows meanwhile).
    if (m_model->hasUsableSpans() || !m_model->parseInBackground())
        m_model->flush();
    if (const bool sizes = takeFigureScales(); sizes || m_rowsStale)
        relayout();
    updateRemoteBanner();
}

void VisualView::hideEvent(QHideEvent *event)
{
    TextView::hideEvent(event);
    if (!m_unpainted && !readActive() && rowsMatchModel())
        m_hiddenTop = {topLine(), topOffset(), topLinePosition()};
    hidePeek();
    invalidateReadChips();
    scheduleToolbarUpdate();
    m_showsParse = false;
    m_unpainted = true;
}

// ---------------------------------------------------------------------------
// Remote pictures

bool VisualView::remoteImagesAllowed() const
{
    return Settings::instance().text(key::remoteImages) != QLatin1String("never")
           && m_model->remoteConsent() == MarkdownModel::RemoteConsent::Allow;
}

QHBoxLayout *VisualView::makeBanner(QFrame *&banner, QLabel *&label, const QString &name)
{
    banner = new QFrame(this);
    banner->setObjectName(name);
    banner->setAttribute(Qt::WA_StyledBackground);
    // The interface's font, not the editor's, which this view has: all of it,
    // as what a font leaves open a widget takes from its parent.
    QFont font = QApplication::font();
    font.setResolveMask(QFont::AllPropertiesResolved);
    banner->setFont(font);
    auto *layout = new QHBoxLayout(banner);
    // The right edge is left to the lock/pencil pill floating over it.
    layout->setContentsMargins(int(sideMargin), 6, 84, 6);
    layout->setSpacing(8);
    label = new QLabel(banner);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText); // Host names come from the document.
    layout->addWidget(label, 1);
    return layout;
}

void VisualView::resetRareBanner()
{
    if (m_rareBanner) {
        m_rareBanner->hide();
        layoutBanner();
    }
}

void VisualView::showRareBanner()
{
    if (!isVisible() || m_model->rareImagesAllowed() || Settings::instance().text(key::rareImages) != u"ask"
        || (m_rareBanner && !m_rareBanner->isHidden()))
        return;
    if (!m_rareBanner) {
        QLabel *label = nullptr;
        auto *layout = makeBanner(m_rareBanner, label, QStringLiteral("RareImageBanner"));
        label->setText(tr("This document has images in rarely used formats. Load them only if you trust this file."));
        const auto addButton = [&](const QString &text, const QString &mode) {
            auto *button = new QPushButton(text, m_rareBanner);
            button->setObjectName(QStringLiteral("BannerButton"));
            layout->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, mode] {
                if (mode.isEmpty())
                    m_model->allowRareImages();
                else
                    Settings::instance().setValue(key::rareImages, mode);
                setFocus();
            });
        };
        addButton(tr("Load for this document"), {});
        addButton(tr("Always load"), QStringLiteral("always"));
        addButton(tr("Never load"), QStringLiteral("never"));
    }
    m_rareBanner->show();
    layoutBanner();
}

void VisualView::updateRemoteBanner()
{
    QStringList urls;
    if (isVisible() && Settings::instance().text(key::remoteImages) != QLatin1String("never")
        && m_model->remoteConsent() == MarkdownModel::RemoteConsent::Undecided) {
        if (m_remoteUrlsGeneration != m_model->parseGeneration()) {
            // The last parse as it is (blocks() would parse a large document
            // again here, on the GUI thread). Blocks are scanned by their
            // HTML, so after an edit only the changed ones are laid out again.
            m_remoteUrls.clear();
            QSet<QString> seen;
            QHash<size_t, QStringList> scans;
            const RenderContext ctx = context();
            for (int i = 0, n = m_model->parsedBlockCount(); i < n; ++i) {
                const core::Block &block = m_model->parsedBlock(i);
                // (Most blocks can't ask for any: no need to keep their scans.)
                if (!block.has_remote_image)
                    continue;
                const size_t hash = qHash(QByteArrayView(block.html.data(), qsizetype(block.html.size())));
                const auto known = m_remoteScans.constFind(hash);
                const QStringList urls = known != m_remoteScans.constEnd() ? *known : RenderedBlock::remoteImages(block, ctx);
                scans.insert(hash, urls);
                for (const QString &url : urls) {
                    if (!seen.contains(url)) {
                        seen.insert(url);
                        m_remoteUrls.append(url);
                    }
                }
            }
            m_remoteScans = std::move(scans);
            m_remoteUrlsGeneration = m_model->parseGeneration();
        }
        urls = m_remoteUrls;
    }
    if (urls.isEmpty()) {
        if (m_banner && !m_banner->isHidden()) {
            m_banner->hide();
            layoutBanner();
        }
        return;
    }

    if (!m_banner) {
        auto *layout = makeBanner(m_banner, m_bannerText, QStringLiteral("RemoteImageBanner"));
        const auto addButton = [&](const QString &text, MarkdownModel::RemoteConsent consent) {
            auto *button = new QPushButton(text, m_banner);
            button->setObjectName(QStringLiteral("BannerButton"));
            layout->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, consent] {
                // Choosing to load is also the way to try failed pictures again.
                if (consent == MarkdownModel::RemoteConsent::Allow)
                    RemoteImages::instance().clearFailures();
                m_model->setRemoteConsent(consent);
                setFocus();
            });
        };
        addButton(tr("Load images"), MarkdownModel::RemoteConsent::Allow);
        addButton(tr("Don't load"), MarkdownModel::RemoteConsent::Deny);
    }
    // Hosts in order of appearance, with how many pictures each serves.
    QStringList hosts;
    QHash<QString, int> counts;
    for (const QString &url : urls) {
        const QUrl parsed(url);
        const QString host = parsed.port() > 0 ? QStringLiteral("%1:%2").arg(parsed.host()).arg(parsed.port()) : parsed.host();
        if (counts[host]++ == 0)
            hosts.append(host);
    }
    QStringList shown;
    for (const QString &host : hosts)
        shown.append(QStringLiteral("%1 (%2)").arg(host).arg(counts[host]));
    constexpr int maxShown = 4;
    QString text = shown.mid(0, maxShown).join(QLatin1String(", "));
    if (shown.size() > maxShown)
        text += tr(" and %n more host(s)", "", shown.size() - maxShown);
    m_bannerText->setText(tr("%n remote image(s) from %1. Load them only if you trust the links in this file.", "",
                             int(urls.size())).arg(text));
    m_bannerText->setToolTip(plainToolTip(shown.join(u'\n') + QLatin1String("\n\n")
                                          + tr("Pictures on this computer or the local network are never loaded."),
                                          4096));
    m_banner->show();
    layoutBanner();
}

void VisualView::layoutBanner()
{
    int height = 0;
    for (QFrame *banner : {m_banner, m_rareBanner}) {
        if (!banner || banner->isHidden())
            continue;
        const int width = viewport()->width();
        const int rows = banner->layout()->totalHeightForWidth(width);
        banner->setGeometry(0, height, width, rows);
        height += rows;
    }
    if (height != m_bannerHeight) {
        m_bannerHeight = height;
        setViewportMargins(0, height, 0, 0);
    }
}

void VisualView::setScrollChars(int chars)
{
    chars = chars <= 0 ? 0 : qBound(20, chars, 200);
    if (m_scrollChars == chars)
        return;
    m_scrollChars = chars;
    updateScrollMargins();
}

void VisualView::updateScrollMargins()
{
    // Read mode places its own columns. In Scroll, equal margins centre the
    // column; when the view is narrower than the wish, the usual margin stays
    // and the text takes all the room, as before.
    qreal side = sideMargin;
    if (m_scrollChars > 0 && !readActive()) {
        const qreal wanted = m_scrollChars * bodyCharWidth();
        side = qMax<qreal>(sideMargin, qFloor((viewport()->width() - wanted) / 2));
    }
    if (side != m_scrollSide) {
        m_scrollSide = side;
        setTextMargins(side, side, topMargin);
    }
}

void VisualView::resizeEvent(QResizeEvent *event)
{
    invalidateReadChips();
    const bool anchor = event->oldSize().isValid() && !m_rows.empty() && rowsMatchModel();
    const std::optional<Place> kept = anchor ? std::optional<Place>(place()) : std::nullopt;
    updateScrollMargins(); // (Before the relayout the resize brings.)
    TextView::resizeEvent(event);
    if (kept)
        restorePlace(*kept);
    layoutBanner();
    scheduleToolbarUpdate();
    placeReadControls();
    if (readActive())
        noteReadScreen();
    // Figures fit the height shown: only blocks with them render again. (So
    // do they when another number of columns fits, with sizes of its own.)
    if (const bool sizes = takeFigureScales(); sizes || (m_figuresRendered && figureBoxHeight() != m_rendersFigureHeight))
        relayout();
}

// ---------------------------------------------------------------------------
// Table toolbar

void VisualView::scheduleToolbarUpdate()
{
    if (m_toolbarUpdatePending)
        return;
    m_toolbarUpdatePending = true;
    QTimer::singleShot(0, this, [this] {
        m_toolbarUpdatePending = false;
        updateTableToolbar();
    });
}

void VisualView::updateTableToolbar()
{
    const auto hideToolbar = [this] {
        if (m_tableToolbar)
            m_tableToolbar->hide();
    };
    // The box over a cell follows its cell (the view scrolled, was resized or
    // re-rendered); one whose cell is gone ends there.
    if (m_cellEditor && !placeCellEditor())
        closeCellEditor(TableCellEditor::Exit::FocusLost);
    if (!isVisible() || isReadOnly() || !(m_hasFocus || m_cellEditor) || cursorCount() != 1 || !markdownEditing())
        return hideToolbar();
    const md::TableInfo info = tableAtCaret();
    if (!info.found)
        return hideToolbar();
    qreal firstTop = 0;
    qreal firstBottom = 0;
    qreal lastTop = 0;
    qreal lastBottom = 0;
    bool firstShown = false;
    bool lastShown = false;
    qreal left = textLeft();
    int right = viewport()->width();
    if (readActive()) {
        // In columns: over (or under) what the column the caret, the cell
        // box or the selection is in shows of the table.
        const QRectF area = tableAreaInColumn(info.firstLine, info.lastLine);
        if (area.isNull())
            return hideToolbar();
        firstShown = lastShown = true;
        firstTop = area.top();
        lastBottom = area.bottom();
        left = area.left();
        // It ends with its column, before the text of the next.
        right = readColumnRect(readColumnOf(area)).right() + 1;
    } else {
        firstShown = lineBounds(info.firstLine, &firstTop, &firstBottom);
        lastShown = lineBounds(info.lastLine, &lastTop, &lastBottom);
    }
    if (!firstShown && !lastShown && document()->findBlock(primaryCaret().position).blockNumber() > info.lastLine)
        return hideToolbar();

    if (!m_tableToolbar) {
        m_tableToolbar = new TableToolbar(viewport());
        connect(m_tableToolbar, &TableToolbar::operation, this, &VisualView::toolbarOperation);
        connect(m_tableToolbar->moreMenu(), &QMenu::aboutToShow, this, [this] {
            m_tableToolbar->moreMenu()->clear();
            // The buttons act on selected cells: so must what stands in for
            // the ones that found no room.
            if (m_tableSel.active && m_tableToolbar->isShortened())
                populateSelectionMenu(m_tableToolbar->moreMenu());
            else
                populateTableMenu(m_tableToolbar->moreMenu());
        });
    }
    // A press on the toolbar gives the focus to the first widget up from the
    // button that takes it on a click (QApplication), the view: that would end
    // the cell box, and the toolbar with it, before the button is released.
    // The search stops at a widget whose focus proxy has the focus already.
    m_tableToolbar->setFocusProxy(m_cellEditor);
    m_tableToolbar->setState(m_tableSel.active ? selectionInfo() : info);
    left += sectionIndent(rowOfLine(info.firstLine)) - activeBarInset;
    m_tableToolbar->fitTo(qMin(right, viewport()->width()) - qMax(0, int(left)));
    const QSize size = m_tableToolbar->size();
    constexpr int gap = 4;
    // Above the table; else below it; else (it covers the viewport) at the top.
    int y = 2;
    if (firstShown && firstTop - size.height() - gap >= 0)
        y = int(firstTop) - size.height() - gap;
    else if (lastShown && lastBottom + size.height() + gap <= viewport()->height())
        y = int(lastBottom) + gap;
    const int x = qBound(0, int(left), qMax(0, viewport()->width() - size.width()));
    m_tableToolbar->move(x, y);
    m_tableToolbar->show();
    m_tableToolbar->raise();
}

QRectF VisualView::tableAreaInColumn(int firstLine, int lastLine)
{
    int column = -1;
    if (m_cellEditor)
        column = readColumnOf(QRectF(m_cellEditor->geometry()));
    else if (const QList<QRectF> selected = selectionViewRects(); !selected.isEmpty())
        column = readColumnOf(selected.first());
    else if (const QRectF caret = caretRect(primaryCaret().position); !caret.isNull())
        column = readColumnOf(caret);
    if (column < 0)
        return {};
    QRectF area;
    for (int index = rowOfLine(firstLine); index <= rowOfLine(lastLine); ++index) {
        for (const RowPart &part : rowParts(index)) {
            if (part.column == column)
                area = area.isNull() ? part.rect : area.united(part.rect);
        }
    }
    return area;
}

void VisualView::toolbarOperation(md::TableOp op)
{
    // Choosing the alignment a column has goes back to the default.
    const md::TableInfo info = tableAtCaret();
    const struct
    {
        md::TableOp op;
        md::TableAlignment alignment;
    } same[] = {{md::TableOp::AlignLeft, md::TableAlignment::Left},
                {md::TableOp::AlignCenter, md::TableAlignment::Center},
                {md::TableOp::AlignRight, md::TableAlignment::Right}};
    for (const auto &s : same) {
        if (s.op == op && info.found && info.alignment == s.alignment)
            op = md::TableOp::AlignNone;
    }
    if (m_tableSel.active)
        selectionOperation(op);
    else
        editTable(op);
    setFocus();
}

// ---------------------------------------------------------------------------
// Cell editing

bool VisualView::tableCellPressed(const Row &r, const QPointF &point, QMouseEvent *event)
{
    if (isReadOnly() || !markdownEditing() || (event->modifiers() & ~Qt::KeypadModifier))
        return false;
    const Render *render = rendered(r);
    if (!render)
        return false;
    const auto hit = render->block->tableCellAt(point);
    if (!hit || !checkTable(r, render).ok)
        return false;
    // Consumed: the caret stays where it is. A click (no drag) opens the box
    // when the button comes up; a drag selects the cells from this one to
    // where the button comes up (see mouseMoveEvent).
    m_pendingCell = {true, r.firstLine, hit->row, hit->col, event->position().toPoint(), point};
    return true;
}

const VisualView::TableCheck &VisualView::checkTable(const Row &r, const Render *render)
{
    const int revision = document()->revision();
    TableCheck &check = m_tableCheck;
    if (check.line == r.firstLine && check.revision == revision && check.block == render->block.get())
        return check;
    check = {};
    check.line = r.firstLine;
    check.revision = revision;
    check.block = render->block.get();
    // The block must be one table (and not, say, front matter, shown as a
    // table), the rendered one with the cells the source has: a pipe table,
    // or an HTML block that renders as nothing but its <table>.
    int at = 0;
    md::TableInfo info = md::tableInfo(render->source, 0, 0);
    if (!info.found) {
        static const QRegularExpression tag(QStringLiteral("^ {0,3}<table[\\s>/]"),
                                            QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
        if (const QRegularExpressionMatch m = tag.match(render->source); m.hasMatch()) {
            at = int(QStringView(render->source).first(m.capturedStart()).count(u'\n'));
            info = md::tableInfo(render->source, at, 0);
        }
    }
    const int lines = r.lastLine - r.firstLine;
    const QSize cells = render->block->tableCells();
    check.ok = info.found && info.firstLine == at && info.lastLine <= lines && (info.html || info.lastLine == lines)
               && cells.height() == info.rows && cells.width() == info.cols;
    check.at = at;
    check.info = info;
    // Not in a table with merged cells, where a row or column is not a row
    // or column of the source.
    check.canInsert = check.ok && md::tableOpAvailable(info, md::TableOp::RowBelow)
                      && md::tableOpAvailable(info, md::TableOp::ColumnRight);
    return check;
}

bool VisualView::openCellEditor(int line, int row, int col)
{
    clearTableSelection();
    if (m_cellEditor)
        closeCellEditor(TableCellEditor::Exit::Commit);
    const int index = rowOfLine(line);
    if (index < 0 || index >= rowCount())
        return false;
    const Row r = this->row(index);
    if (!r.rendered || r.firstLine != line)
        return false;
    const Render *render = rendered(r);
    if (!render)
        return false;
    const TableCheck &check = checkTable(r, render);
    if (!check.ok || row >= check.info.rows || col >= check.info.cols)
        return false;
    const int at = check.at;
    const md::TableCell cell = md::tableCell(render->source, at, row, col);
    if (!cell.found)
        return false;

    m_cell = {line, at, row, col, cell.text, cell.text, cell.text};
    if (!m_cellEditor) {
        m_cellEditor = new TableCellEditor(viewport());
        connect(m_cellEditor, &TableCellEditor::finished, this, [this](TableCellEditor::Exit how) { closeCellEditor(how); });
        connect(m_cellEditor, &QPlainTextEdit::textChanged, this, [this] {
            if (m_cellEditor && m_cellEditor->toPlainText() != m_cell.taken)
                Q_EMIT cellTyped();
        });
    }
    m_cellEditor->setFont(context().font);
    m_cellEditor->open(cell.text);
    if (!placeCellEditor()) {
        TableCellEditor *editor = m_cellEditor;
        m_cellEditor = nullptr;
        m_cell = {};
        delete editor;
        return false;
    }
    setTableTarget(line + at, row, col);
    m_cellEditor->show();
    m_cellEditor->raise();
    m_cellEditor->setFocus(Qt::MouseFocusReason);
    scheduleToolbarUpdate();
    return true;
}

bool VisualView::placeCellEditor()
{
    if (!m_cellEditor || m_cell.line < 0)
        return false;
    if (m_takingCell)
        return true; // (Between the old text and the new: placed when done.)
    const int index = rowOfLine(m_cell.line);
    if (index < 0 || index >= rowCount())
        return false;
    const Row r = row(index);
    if (!r.rendered || r.firstLine != m_cell.line)
        return false;
    const Render *render = rendered(r);
    if (!render)
        return false;
    const md::TableCell cell = md::tableCell(render->source, m_cell.at, m_cell.row, m_cell.col);
    const auto rect = render->block->tableCellRect(m_cell.row, m_cell.col);
    if (!cell.found || !rect || cell.text != m_cell.original)
        return false;
    // The cell's line is where the view scrolls to when the cell is out of view.
    const int sourceLine = m_cell.line + cell.line;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (readActive()) {
            // Over the part of the table that has the cell, not wider than its
            // column (a wide table slides to it).
            showReadAcross(index, rect->left(), rect->right());
            const std::optional<RowPart> part = partOfTableAt(index, rect->center().y());
            if (part) {
                const QRectF cellRect = rect->translated(part->origin);
                const qreal left = qMax(cellRect.left(), part->rect.left());
                const int width = qBound(60, int(cellRect.right() - left), qMax(60, int(part->rect.right() - left)));
                m_cellEditor->place(QPoint(int(left), int(cellRect.top())), width, int(cellRect.height()));
                return true;
            }
            if (attempt == 0)
                showReadLine(index, rect->center().y());
            continue;
        }
        qreal top = 0;
        qreal bottom = 0;
        if (lineBounds(m_cell.line, &top, &bottom)) {
            const qreal y = top + rect->top();
            if (y + rect->height() > 0 && y < viewport()->height()) {
                const int width = qBound(60, int(rect->width()), qMax(60, viewport()->width() - int(textLeft() + rect->left())));
                m_cellEditor->place(QPoint(int(textLeft() + rect->left()), int(y)), width, int(rect->height()));
                return true;
            }
        }
        if (attempt == 0)
            scrollToLine(sourceLine);
    }
    return false;
}

// The part of a table on the screen that shows its y: the row itself, or, for
// a header only repeated here, where it is repeated.
std::optional<VisualView::RowPart> VisualView::partOfTableAt(int index, qreal y)
{
    std::optional<RowPart> repeated;
    for (const RowPart &part : rowParts(index)) {
        const qreal at = part.origin.y() + y;
        if (at < part.rect.top() || at >= part.rect.bottom())
            continue;
        if (!part.header)
            return part;
        if (!repeated)
            repeated = part;
    }
    return repeated;
}

void VisualView::insertTable(int rows, int cols)
{
    const int first = insertTableLines(rows, cols, true);
    if (first < 0)
        return;
    const md::TableInfo info = tableInfoAt(first, 0);
    if (info.found && !isReadOnly()) {
        // The caret below the table (past the blank line after it), so the
        // table is shown as a table, not as its source.
        const int below = qMin(info.lastLine + 2, document()->blockCount() - 1);
        if (below > info.lastLine) {
            setTextCursor(QTextCursor(document()->findBlockByNumber(below)));
            m_model->flush();
            if (openCellEditor(first, 0, 0)) {
                m_cellEditor->selectAll();
                return;
            }
        }
    }
    moveToTableCell(first, 0, 0); // Its source, then: the header selected.
}

void VisualView::tableTargetEditing()
{
    // A command of the table (the toolbar, a menu) is about to change it: the
    // text typed so far goes in first.
    closeCellEditor(TableCellEditor::Exit::Commit);
}

bool VisualView::setCellText(const CellTarget &cell, const QString &text)
{
    if (text == cell.taken
        || !editTableAt(cell.line + cell.at, md::TableOp::SetCell, cell.row, cell.col, text, false))
        return false;
    m_model->flush(); // Show the new text (and widths) now.
    return true;
}

void VisualView::takeCellText()
{
    if (!m_cellEditor || m_takingCell)
        return;
    const QString text = m_cellEditor->toPlainText();
    {
        const QScopedValueRollback taking(m_takingCell, true);
        if (!setCellText(m_cell, text))
            return;
    }
    // The box goes on with the cell as it is now. (Its own text stays as
    // typed: the document has no space at the end, for example.)
    m_cell.taken = text;
    m_cell.original = tableCellOf(m_cell.line + m_cell.at, m_cell.row, m_cell.col).text;
    scheduleToolbarUpdate();
}

void VisualView::closeCellEditor(TableCellEditor::Exit how)
{
    using Exit = TableCellEditor::Exit;
    if (!m_cellEditor)
        return;
    // Forget the box first: closing it moves the focus, which ends it again.
    TableCellEditor *editor = m_cellEditor;
    m_cellEditor = nullptr;
    const CellTarget cell = m_cell;
    m_cell = {};
    setTableTarget(-1);
    // (Esc also takes back what a save meanwhile has put into the document.)
    const QString text = how == Exit::Cancel ? cell.opened : editor->toPlainText();
    editor->hide();
    editor->deleteLater();
    if (how != Exit::FocusLost)
        setFocus(Qt::OtherFocusReason);

    setCellText(cell, text);
    scheduleToolbarUpdate();

    // Tab, Shift+Tab and the arrows go on to the next cell.
    if (how == Exit::Commit || how == Exit::Cancel || how == Exit::FocusLost)
        return;
    const md::TableCell now = tableCellOf(cell.line + cell.at, cell.row, cell.col);
    if (!now.found)
        return;
    const md::TableInfo info = tableInfoAt(now.line, now.start);
    int row = cell.row;
    int col = cell.col;
    switch (how) {
    case Exit::Next:
        if (col + 1 < info.cols) {
            ++col;
        } else if (row + 1 < info.rows) {
            ++row;
            col = 0;
        } else {
            // Past the last cell: a new row.
            if (!editTableAt(cell.line + cell.at, md::TableOp::RowBelow, row, 0, {}, false))
                return;
            m_model->flush();
            ++row;
            col = 0;
        }
        break;
    case Exit::Previous:
        if (col > 0) {
            --col;
        } else if (row > 0) {
            --row;
            col = info.cols - 1;
        } else {
            return;
        }
        break;
    case Exit::Up:
        if (row == 0)
            return;
        --row;
        break;
    case Exit::Down:
        if (row + 1 >= info.rows)
            return;
        ++row;
        break;
    default:
        return;
    }
    openCellEditor(cell.line, row, col);
}

void VisualView::rebuildRows()
{
    const int lines = document()->blockCount();
    // Shown before a large document is parsed: its source stands in, line
    // by line, until the worker is done (see MarkdownModel::parseInBackground).
    if (m_model->isAwaitingParse()
        || (!m_model->hasUsableSpans() && !m_showsParse && m_model->parseInBackground())) {
        if (m_standIn && int(m_lineToRow.size()) == lines)
            return;
        m_rows.clear();
        ++m_readRevision;
        m_rows.reserve(lines);
        m_lineToRow.resize(lines);
        for (int line = 0; line < lines; ++line) {
            m_lineToRow[line] = line;
            m_rows.push_back({{line, line, false}, -1});
        }
        m_flatRuns.clear();
        m_expandedBlocks.clear();
        m_partSpans.clear();
        m_itemSpans.clear();
        m_itemLists.clear();
        m_itemRows.clear();
        m_rowsExpanded.clear();
        m_rowsStale = false;
        m_rowsRevision = -1;
        const bool wasStandIn = std::exchange(m_standIn, true);
        if (!wasStandIn && m_readMode) {
            // Read mode waits for the parse, scrolling meanwhile.
            setScrollBarsHidden(false);
            placeReadControls();
        }
        return;
    }
    // The rendered rows that replace the stand-in keep its place.
    std::optional<Place> keptPlace;
    const bool standInEnds = m_standIn;
    if (m_standIn) {
        keptPlace = place();
        m_standIn = false;
    }
    m_showsParse = true;
    const auto &spans = m_model->spans();
    // A document just opened: its blocks start as the preference says.
    if (m_startFoldsDue && !m_model->hasPendingEdits()) {
        m_startFoldsDue = false;
        if (Settings::instance().flag(key::blocksStartCollapsed))
            collapseBlocks(false); // (Marks the rows stale.)
    }
    syncSections();

    // Blocks open for editing only while this view has focus, so a document
    // opens (and stays, when you look elsewhere) fully rendered.
    // While the mouse is selecting, rows stay as they are: blocks must not
    // swap to source and shift under the pointer mid-drag. mouseReleaseEvent
    // applies the expansion once the selection is made.
    if (isMouseSelecting() && !m_rows.empty() && !m_rowsStale && int(m_lineToRow.size()) == lines
        && m_rowsRevision == m_model->revision())
        return;

    // The open blocks close when the caret moves out of them (a move: no
    // edit since the rows were built).
    if (m_sourceOpen && !m_openLines.empty() && !m_rowsStale && m_rowsRevision == m_model->revision()
        && int(m_lineToRow.size()) == lines) {
        const int caret = document()->findBlock(primaryCaret().position).blockNumber();
        if (std::none_of(m_openLines.begin(), m_openLines.end(),
                         [caret](const auto &range) { return range.first <= caret && caret <= range.second; }))
            m_sourceOpen = false;
    }
    // Line ranges carets touch, widened to whole spans, sorted and merged:
    // the open blocks.
    std::vector<std::pair<int, int>> expanded;
    if (!isReadOnly() && m_sourceOpen) {
        for (const CaretRange &c : caretRanges()) {
            int from = document()->findBlock(c.start()).blockNumber();
            int to = document()->findBlock(c.end()).blockNumber();
            if (const int s = m_model->spanAt(from); s >= 0)
                from = spans[s].first;
            if (const int s = m_model->spanAt(to); s >= 0)
                to = spans[s].last;
            expanded.push_back({from, to});
        }
        std::sort(expanded.begin(), expanded.end());
        std::vector<std::pair<int, int>> merged;
        for (const auto &range : expanded) {
            if (!merged.empty() && range.first <= merged.back().second)
                merged.back().second = qMax(merged.back().second, range.second);
            else
                merged.push_back(range);
        }
        expanded = std::move(merged);
    }
    m_openLines = expanded;
    if (!hasFocus())
        expanded.clear();
    // A caret on a blank line between blocks (or between the blocks of
    // lines edited in rendered text) shows that line as source.
    std::vector<int> caretGaps;
    if (!isReadOnly() && hasFocus()) {
        for (const CaretRange &c : caretRanges()) {
            const QTextBlock block = document()->findBlock(c.position);
            const int line = block.blockNumber();
            const int at = m_model->spanAt(line);
            if (at < 0 || (spans[at].block < 0 && isBlank(block.text())))
                caretGaps.push_back(line);
        }
        std::sort(caretGaps.begin(), caretGaps.end());
    }
    // Folds the carets are in open (the view has the focus: a caret moved
    // there by the user; the other half of a split mirrors its carets
    // without), or on purpose (revealCaret). A caret at the very start of a
    // chip is on the chip, which stays shut.
    const bool revealing = std::exchange(m_revealPending, false);
    std::vector<int> foldCarets;
    if (!m_folds.empty() && (hasFocus() || revealing)) {
        for (const CaretRange &c : caretRanges())
            foldCarets.push_back(c.position);
        std::sort(foldCarets.begin(), foldCarets.end());
    }
    if (!m_rowsStale && m_rowsRevision == m_model->revision() && int(m_lineToRow.size()) == lines
        && expanded == m_rowsExpanded && caretGaps == m_rowsCaretGaps && foldCarets == m_rowsFoldCarets && !revealing)
        return;

    // The rows an edit left alone stay as they are (see patchRows).
    ++m_readRevision;
    m_rowsPatched = false;
    // Queries come in ascending line order, so one pass over the ranges.
    size_t next = 0;
    const auto touched = [&](int first, int last) {
        while (next < expanded.size() && expanded[next].second < first)
            ++next;
        return next < expanded.size() && expanded[next].first <= last;
    };
    int liveFirst = -1;
    int liveLast = -2;
    liveLines(&liveFirst, &liveLast);
    // Folds by their first line; each is kept if its block is still there, of
    // its kind, and nothing opens it.
    std::unordered_map<int, size_t> foldAt;
    std::vector<bool> keepFold;
    // Whether a caret is in lines [first, last] (not at the start of `first`
    // unless the user asked to go there).
    const auto caretIn = [&](int first, int last) {
        QTextDocument *doc = document();
        for (const int position : foldCarets) {
            const QTextBlock block = doc->findBlock(position);
            const int caretLine = block.blockNumber();
            if (caretLine < first || caretLine > last)
                continue;
            if (!revealing && caretLine == first && position == block.position())
                continue;
            return true;
        }
        return false;
    };
    // Whether nothing open for editing, and no caret, is in lines [from, to].
    const auto quiet = [&](int from, int to) {
        const auto gap = std::lower_bound(caretGaps.begin(), caretGaps.end(), from);
        return (gap == caretGaps.end() || *gap > to)
               && std::none_of(expanded.begin(), expanded.end(),
                               [&](const auto &range) { return range.first <= to && range.second >= from; });
    };
    // Pictures that stand together in paragraphs of their own are one row:
    // the last span of the one that starts with span s. A caret between them
    // divides it, and so does one that is collapsed among some that are not
    // (`shut`: s is; up to span `opened` they all count as open).
    const auto joinedEnd = [&](size_t s, bool shut, size_t opened) {
        const int block = spans[s].block;
        const figures::PictureGroup *group = block >= 0 ? groupOfBlock(block) : nullptr;
        if (!group || group->lastBlock <= block
            || howShown(groupChoice(group->pictures)) == PicturesTogether::OneBelowTheOther)
            return s;
        size_t t = s;
        while (t + 1 < spans.size() && spans[t + 1].block == spans[t].block + 1 && spans[t + 1].block <= group->lastBlock
               && quiet(spans[t].last + 1, qMin(spans[t + 1].last, lines - 1))
               && (t + 1 <= opened || foldAt.contains(spans[t + 1].first) == shut))
            ++t;
        return t;
    };
    const auto gapRow = [&](int l) {
        m_lineToRow[l] = int(m_rows.size());
        m_rows.push_back({{l, l, !touched(l, l) && !std::binary_search(caretGaps.begin(), caretGaps.end(), l)}, -1});
    };
    // The rows of lines [line, end] from span s on (the lines of the spans from
    // s, and the gaps between them); false if they did not end at `end`.
    const auto build = [&](int line, const int end, size_t s) {
        while (line <= end) {
            while (s < spans.size() && spans[s].first < line)
                ++s;
            if (s < spans.size() && spans[s].first == line) {
                const MarkdownModel::Span &span = spans[s];
                int last = qMin(span.last, lines - 1);
                const bool open = touched(line, last);
                if (open)
                    m_expandedBlocks.insert(int(s));
                size_t end = open ? s : joinedEnd(s, foldAt.contains(line), s);
                if (end > s)
                    last = qMin(spans[end].last, lines - 1);
                // A fold on this block: a chip instead of it, or the section under
                // a heading hidden (the heading's rows below run on over it).
                int hiddenLast = -1;
                QString hint;
                size_t after = s + 1;
                bool closed = false; // It is the summary of a closed section.
                const size_t firstRow = m_rows.size();
                if (const auto fold = foldAt.find(line); fold != foldAt.end()) {
                    const int blockIndex = span.block >= 0 ? span.block : span.previous;
                    // Edited with nothing parsed to say what it is: nothing
                    // changes until the reparse.
                    if (blockIndex < 0) {
                        keepFold[fold->second] = true;
                    } else if (blockClass(blockIndex).kind == m_folds[fold->second].kind) {
                        if (m_folds[fold->second].kind == FoldKind::Details) {
                            // The spans after the summary's, up to that of the end tag.
                            const int lastBlock = sectionOf(blockIndex).end - 1;
                            size_t t = s + 1;
                            for (bool ends = lastBlock == blockIndex; !ends && t < spans.size(); ++t) {
                                const int under = spans[t].block >= 0 ? spans[t].block : spans[t].previous;
                                if (under > lastBlock)
                                    break;
                                ends = under == lastBlock;
                                hiddenLast = qMin(spans[t].last, lines - 1);
                            }
                            if (open) {
                                // Its tags are being edited: all of it shows meanwhile.
                                keepFold[fold->second] = true;
                                hiddenLast = -1;
                            } else if (!caretIn(last + 1, hiddenLast) && !caretInSectionStart(line, last, foldCarets)) {
                                keepFold[fold->second] = true;
                                closed = true;
                                after = t;
                                for (size_t u = s + 1; u < t; ++u) {
                                    if (const auto inner = foldAt.find(spans[u].first); inner != foldAt.end())
                                        keepFold[inner->second] = true;
                                }
                            } else {
                                hiddenLast = -1; // A caret opens it.
                            }
                        } else if (m_folds[fold->second].kind != FoldKind::Heading) {
                            if (!caretIn(line, last)) {
                                for (size_t u = s; u <= end; ++u) {
                                    if (const auto inner = foldAt.find(spans[u].first); inner != foldAt.end())
                                        keepFold[inner->second] = true;
                                }
                                for (int l = line; l <= last; ++l)
                                    m_lineToRow[l] = int(m_rows.size());
                                RowInfo chip{{line, last, true}, int(s)};
                                chip.chip = true;
                                if (end > s) {
                                    chip.lastSpan = int(end);
                                    chip.joined = true;
                                }
                                m_rows.push_back(chip);
                                line = last + 1;
                                s = end + 1;
                                continue;
                            }
                            if (!open) {
                                end = joinedEnd(s, false, end);
                                last = qMin(spans[end].last, lines - 1);
                            }
                        } else {
                            // The spans of the blocks under the heading.
                            const Section &section = sectionOf(blockIndex);
                            size_t t = s + 1;
                            for (; t < spans.size(); ++t) {
                                const int under = spans[t].block >= 0 ? spans[t].block : spans[t].previous;
                                if (under >= section.end)
                                    break;
                                hiddenLast = qMin(spans[t].last, lines - 1);
                            }
                            if (hiddenLast < 0) {
                                keepFold[fold->second] = true; // Nothing under it (yet).
                            } else if (!caretIn(last + 1, hiddenLast)) {
                                keepFold[fold->second] = true;
                                hint = section.hint;
                                after = t; // The loop goes on past the hidden spans.
                                // What is folded inside stays folded, for when it shows.
                                for (size_t u = s + 1; u < t; ++u) {
                                    if (const auto inner = foldAt.find(spans[u].first); inner != foldAt.end())
                                        keepFold[inner->second] = true;
                                }
                            } else {
                                hiddenLast = -1; // A caret opens it.
                            }
                        }
                    }
                }
                if (!open && (span.block >= 0 || span.previous >= 0) && itemRows(int(s), line, last)) {
                    // A long list: a row an item.
                } else if (!open && span.block < 0 && line <= liveLast && last >= liveFirst) {
                    // Lines edited in rendered text show the blocks a parse of
                    // their own source makes, with blank lines between them.
                    const rust::Vec<core::Block> &blocks = liveBlocks(m_model->sourceText(line, last));
                    const QList<figures::PictureGroup> groups
                        = blocks.size() > 1 ? figures::pictureGroups({blocks.data(), blocks.size()})
                                            : QList<figures::PictureGroup>();
                    int l = line;
                    for (size_t i = 0; i < blocks.size(); ++i) {
                        const int first = line + int(blocks[i].first_line);
                        int end = qMin(last, line + int(blocks[i].last_line));
                        if (first < l || end < first)
                            continue;
                        while (l < first)
                            gapRow(l++);
                        // Pictures that stand together: one row, as above.
                        const auto group = std::find_if(groups.begin(), groups.end(), [i](const auto &g) {
                            return g.firstBlock <= int(i) && int(i) < g.lastBlock;
                        });
                        bool joined = false;
                        if (group != groups.end()
                            && howShown(groupChoice(group->pictures, placeOfSpan(int(s)))) != PicturesTogether::OneBelowTheOther) {
                            for (; int(i) < group->lastBlock; ++i) {
                                const int to = line + int(blocks[i + 1].last_line);
                                if (to > last || !quiet(end + 1, to))
                                    break;
                                end = to;
                                joined = true;
                            }
                        }
                        for (; l <= end; ++l)
                            m_lineToRow[l] = int(m_rows.size());
                        m_rows.push_back({{first, end, true}, int(s)});
                        m_rows.back().joined = joined;
                    }
                    while (l <= last)
                        gapRow(l++);
                } else if (open || (span.block < 0 && span.previous < 0)) {
                    // Edited lines with nothing parsed to stand in show as
                    // source until the reparse.
                    for (int l = line; l <= last; ++l) {
                        m_lineToRow[l] = int(m_rows.size());
                        m_rows.push_back({{l, l, false}, int(s)});
                    }
                } else if (madeInParts(int(s))) {
                    // A row a part, so that only the parts on screen are laid out.
                    m_partSpans.insert(int(s));
                    for (int from = line; from <= last; from += RenderedBlock::partLines) {
                        const int to = qMin(last, from + RenderedBlock::partLines - 1);
                        for (int l = from; l <= to; ++l)
                            m_lineToRow[l] = int(m_rows.size());
                        m_rows.push_back({{from, to, true}, int(s)});
                    }
                } else {
                    for (int l = line; l <= last; ++l)
                        m_lineToRow[l] = int(m_rows.size());
                    m_rows.push_back({{line, last, true}, int(s)});
                    if (end > s) {
                        m_rows.back().lastSpan = int(end);
                        m_rows.back().joined = true;
                        after = end + 1;
                    }
                }
                line = last + 1;
                if (closed && firstRow < m_rows.size())
                    m_rows[firstRow].closed = m_rows[firstRow].row.rendered;
                if (hiddenLast >= 0) {
                    // The heading's last row runs on over what is hidden; the
                    // hint shows after the heading.
                    for (int l = line; l <= hiddenLast; ++l)
                        m_lineToRow[l] = int(m_rows.size()) - 1;
                    RowInfo &heading = m_rows.back();
                    if (heading.row.rendered && heading.span == int(s)) {
                        heading.row.lastLine = hiddenLast;
                        heading.folded = true;
                        heading.hint = hint;
                    }
                    line = hiddenLast + 1;
                }
                s = after;
                continue;
            }
            // A line outside every block (blank): a small gap unless edited.
            gapRow(line++);
        }
        return line == end + 1;
    };
    if (patchRows(expanded, caretGaps, foldCarets, revealing, foldAt, keepFold, build)) {
        m_rowsPatched = true;
    } else {
        // Rows that matched the document and now open or close for editing
        // (a caret moved into a table, a selection ended in it) change height and
        // count: the top of the view stays at the same source line, or a click
        // among the last rows of a long table would scroll to its first row.
        if (!keptPlace && !m_rows.empty() && !m_rowsStale && m_rowsRevision == m_model->revision()
            && int(m_lineToRow.size()) == lines)
            keptPlace = place();

        m_rows.clear();
        m_rows.reserve(spans.size() * 2 + 16);
        m_expandedBlocks.clear();
        m_partSpans.clear();
        m_itemSpans.clear();
        m_itemLists.clear();
        m_itemRows.clear();
        m_itemGarbage = 0;
        m_lineToRow.assign(lines, 0);
        next = 0;
        keepFold.assign(m_folds.size(), false);
        foldAt.clear();
        for (size_t i = 0; i < m_folds.size(); ++i) {
            if (!m_folds[i].anchor.isNull())
                foldAt.emplace(m_folds[i].anchor.blockNumber(), i);
        }
        build(0, lines - 1, 0);
    }
    // (Runs looked up meanwhile, as place() does, were of the old rows.)
    m_flatRuns.clear();
    // Folds whose block is gone, or is not what it was, are dropped.
    if (std::count(keepFold.begin(), keepFold.end(), false) > 0) {
        std::vector<Fold> kept;
        bool sections = false;
        for (size_t i = 0; i < m_folds.size(); ++i) {
            if (keepFold[i])
                kept.push_back(std::move(m_folds[i]));
            else
                sections = sections || m_folds[i].kind == FoldKind::Details;
        }
        m_folds = std::move(kept);
        if (sections) {
            // The summary has another arrow now (and what follows it in its block).
            m_blockRenderKeys.clear();
            resetRenders();
        }
    }
    m_rowsFoldCaretLines.clear();
    for (const int position : foldCarets)
        m_rowsFoldCaretLines.push_back(document()->findBlock(position).blockNumber());
    m_rowsFoldCarets = std::move(foldCarets);
    m_rowsStale = false;
    m_rowsRevision = m_model->revision();
    m_rowsExpanded = std::move(expanded);
    m_rowsCaretGaps = std::move(caretGaps);
    if (standInEnds && m_readMode) {
        // The parse arrived: read mode shows its columns now.
        setScrollBarsHidden(true);
        placeReadControls();
    }
    if (keptPlace)
        restorePlace(*keptPlace);
}

// An edit leaves the spans before it, and after it, as they were (the model
// moved the later ones by the lines it added): only the edited span and the
// gaps around it need rows again, and typing in a large document does not
// build a row for every block of it on every key. Everything the rows of the
// other spans are made from must be as it was; anything else builds them all.
bool VisualView::patchRows(const std::vector<std::pair<int, int>> &expanded, const std::vector<int> &caretGaps,
                           const std::vector<int> &foldCarets, bool revealing,
                           std::unordered_map<int, size_t> &foldAt, std::vector<bool> &keepFold,
                           const std::function<bool(int, int, size_t)> &build)
{
    if (!m_patchRows || revealing || m_rowsStale || m_standIn || m_rows.empty())
        return false;
    const MarkdownModel::SpanEdit edit = m_model->lastSpanEdit();
    // Rows of the revision just before the edit, and nothing else edited
    // since the parse that the rows of other spans could show differently
    // (they are all parsed blocks: see itemRows).
    if (edit.revisionBefore < 0 || edit.revisionBefore != m_rowsRevision
        || m_model->revision() != edit.revisionBefore + 1 || m_model->unparsedSpans() != 1)
        return false;
    const auto &spans = m_model->spans();
    const int lines = document()->blockCount();
    const int delta = edit.lineDelta;
    const int rows = int(m_rows.size());
    const int s0 = edit.first;
    if (int(m_lineToRow.size()) != lines - delta || s0 < 0 || s0 >= int(spans.size()) || spans[s0].block >= 0)
        return false;
    // The lines of the window: the edited span and the gaps either side, in
    // the lines now (to) and before the edit (oldTo).
    const int from = s0 > 0 ? spans[s0 - 1].last + 1 : 0;
    const int to = s0 + 1 < int(spans.size()) ? spans[s0 + 1].first - 1 : lines - 1;
    const int oldTo = to - delta;
    if (from > oldTo || spans[s0].first < from || qMin(spans[s0].last, lines - 1) > to || to >= lines)
        return false;
    // The rows that covered it.
    const int firstRow = m_lineToRow[from];
    const int lastRow = m_lineToRow[oldTo];
    if (firstRow < 0 || lastRow < firstRow || lastRow >= rows || m_rows[firstRow].row.firstLine != from
        || m_rows[lastRow].row.lastLine != oldTo || (firstRow > 0 && m_rows[firstRow - 1].row.lastLine != from - 1)
        || (firstRow == 0 && from != 0) || (lastRow + 1 < rows && m_rows[lastRow + 1].row.firstLine != oldTo + 1)
        || (lastRow + 1 == rows && oldTo != lines - delta - 1))
        return false;
    int garbage = 0;
    for (int r = firstRow; r <= lastRow; ++r) {
        if (m_rows[r].folded)
            return false;
        garbage += m_rows[r].item >= 0;
    }
    // Lists are rows an item only where their lines are those of the parse
    // (see itemRows): the first line count that differs from the parse's, or
    // the one that matches it again, changes the rows of the lists after.
    if (delta != 0) {
        const auto after = std::find_if(spans.begin() + s0 + 1, spans.end(), [](const auto &s) { return s.block >= 0; });
        if (after != spans.end()) {
            const int shift = after->first - int(m_model->parsedBlock(after->block).first_line);
            if ((shift == 0) != (shift - delta == 0))
                return false;
        }
    }
    // Carets, open blocks and blank lines shown as source: those outside the
    // window are as they were (but for the lines the edit moved).
    const auto inside = [&](const auto &ranges, int lo, int hi) {
        return std::all_of(ranges.begin(), ranges.end(), [&](const auto &r) { return r.first >= lo && r.second <= hi; });
    };
    if (!inside(m_rowsExpanded, from, oldTo) || !inside(expanded, from, to))
        return false;
    std::vector<int> gapsBefore;
    std::vector<int> gapsNow;
    for (const int l : m_rowsCaretGaps) {
        if (l < from)
            gapsBefore.push_back(l);
        else if (l > oldTo)
            gapsBefore.push_back(l + delta);
    }
    for (const int l : caretGaps) {
        if (l < from || l > to)
            gapsNow.push_back(l);
    }
    if (gapsBefore != gapsNow)
        return false;
    if (!foldCarets.empty() || !m_rowsFoldCaretLines.empty()) {
        for (const int l : m_rowsFoldCaretLines) {
            if (l < from || l > oldTo)
                return false;
        }
        for (const int position : foldCarets) {
            const int l = document()->findBlock(position).blockNumber();
            if (l < from || l > to)
                return false;
        }
    }
    // Folds: those after the window stay (their rows move with it), those
    // in it are looked at again. Sections hide blocks after them: a heading
    // folded before the window, or in it, may reach over it.
    keepFold.assign(m_folds.size(), true);
    foldAt.clear();
    if (m_folds.size() > 256)
        return false;
    for (size_t i = 0; i < m_folds.size(); ++i) {
        if (m_folds[i].anchor.isNull())
            return false;
        const int l = m_folds[i].anchor.blockNumber();
        if (m_folds[i].kind == FoldKind::Heading && l <= to)
            return false;
        // (One closed before it ends before it: its row is not in the window.)
        if (m_folds[i].kind == FoldKind::Details && l >= from && l <= to)
            return false;
        if (l >= from && l <= to) {
            keepFold[i] = false;
            foldAt.emplace(l, i);
        }
    }
    // Rows no longer pointed to pile up in the item lists: a lot of them
    // are built again from nothing.
    if (m_itemRows.size() > 4096 && size_t(m_itemGarbage + garbage) * 2 > m_itemRows.size())
        return false;

    // Past the checks: the span numbers of the sets, the lines to rows, and
    // the rows of the window.
    const int spanDelta = 1 - edit.replaced;
    const auto moveSpans = [&](QSet<int> &set) {
        if (set.isEmpty())
            return;
        QSet<int> moved;
        for (const int x : std::as_const(set)) {
            if (x < s0)
                moved.insert(x);
            else if (x >= s0 + edit.replaced)
                moved.insert(x + spanDelta);
        }
        set = std::move(moved);
    };
    moveSpans(m_expandedBlocks);
    moveSpans(m_partSpans);
    moveSpans(m_itemSpans);
    const int oldLength = oldTo - from + 1;
    const int length = to - from + 1;
    if (length > oldLength)
        m_lineToRow.insert(m_lineToRow.begin() + oldTo + 1, length - oldLength, 0);
    else if (length < oldLength)
        m_lineToRow.erase(m_lineToRow.begin() + from + length, m_lineToRow.begin() + from + oldLength);
    std::vector<RowInfo> all;
    all.swap(m_rows);
    if (!build(from, to, size_t(s0))) {
        m_rows.clear(); // (Nothing is left to go on from.)
        return false;
    }
    const int oldCount = lastRow - firstRow + 1;
    const int count = int(m_rows.size());
    for (int l = from; l <= to; ++l)
        m_lineToRow[l] += firstRow;
    if (count != oldCount) {
        for (size_t l = size_t(to) + 1; l < m_lineToRow.size(); ++l)
            m_lineToRow[l] += count - oldCount;
    }
    if (count == oldCount) {
        std::move(m_rows.begin(), m_rows.end(), all.begin() + firstRow);
    } else {
        all.erase(all.begin() + firstRow, all.begin() + lastRow + 1);
        all.insert(all.begin() + firstRow, std::make_move_iterator(m_rows.begin()),
                   std::make_move_iterator(m_rows.end()));
    }
    m_rows.swap(all);
    if (delta != 0 || spanDelta != 0) {
        for (size_t r = size_t(firstRow + count); r < m_rows.size(); ++r) {
            RowInfo &info = m_rows[r];
            info.row.firstLine += delta;
            info.row.lastLine += delta;
            if (info.span >= 0)
                info.span += spanDelta;
            if (info.lastSpan >= 0)
                info.lastSpan += spanDelta;
        }
    }
    m_itemGarbage += garbage;
    return true;
}

QString VisualView::rowsDigest()
{
    QString text;
    QTextStream out(&text);
    for (size_t i = 0; i < m_rows.size(); ++i) {
        const RowInfo &r = m_rows[i];
        out << "row " << i << ": " << r.row.firstLine << '-' << r.row.lastLine << ' ' << r.row.rendered << " span "
            << r.span << " item " << (r.item >= 0) << " chip " << r.chip << " folded " << r.folded << " closed " << r.closed << " hint " << r.hint;
        if (r.joined)
            out << " joined to span " << r.lastSpan;
        if (r.item >= 0) {
            const ItemRow &item = m_itemRows[r.item];
            const ItemList &list = m_itemLists[item.list];
            out << " | list " << list.ordered << list.markers << list.start << ' ' << list.block << " live "
                << list.live.size();
            for (const ItemList::Live &live : list.live)
                out << " [" << live.html << ' ' << live.math.size() << ']';
            out << " | " << item.index << ' ' << item.from << ' ' << item.to << ' ' << item.line << ' ' << item.taskBase
                << ' ' << item.live << ' ' << item.parsed;
        }
        out << '\n';
    }
    out << "lines:";
    for (const int row : m_lineToRow)
        out << ' ' << row;
    const auto sorted = [&](const char *name, const QSet<int> &set) {
        QList<int> values(set.begin(), set.end());
        std::sort(values.begin(), values.end());
        out << '\n' << name << ':';
        for (const int v : values)
            out << ' ' << v;
    };
    sorted("expanded", m_expandedBlocks);
    sorted("parts", m_partSpans);
    sorted("items", m_itemSpans);
    out << "\nfolds:" << m_folds.size();
    for (const Fold &fold : m_folds)
        out << ' ' << fold.anchor.blockNumber() << ':' << int(fold.kind);
    return text;
}

VisualView::Place VisualView::place()
{
    // Read mode keeps its place as a line position of its own.
    if (readActive())
        return {m_readLinePosition, false};
    qreal top = 0;
    const int bottom = rowAt(viewport()->height() - 1, &top);
    const int caret = document()->findBlock(primaryCaret().position).blockNumber();
    // Until it is painted again the rows have rough heights, mostly less than
    // the real ones: the row at the top would seem to be scrolled past.
    const bool asHidden = m_unpainted && m_hiddenTop.line == topLine() && m_hiddenTop.offset == topOffset();
    return {asHidden ? m_hiddenTop.position : topLinePosition(), caret >= topLine() && (bottom < 0 || caret <= row(bottom).lastLine)};
}

void VisualView::restorePlace(const Place &place)
{
    if (readActive()) {
        if (place.top != m_readLinePosition) {
            m_readLinePosition = place.top;
            m_readNeedsStart = true;
            viewport()->update();
        }
        return;
    }
    scrollToLinePosition(place.top);
    if (place.caretShown)
        ensureCursorVisible();
}

int VisualView::rowCount() const
{
    return qMax(1, int(m_rows.size()));
}

TextView::Row VisualView::row(int index) const
{
    if (index < 0 || index >= int(m_rows.size()))
        return {0, 0, false};
    return m_rows[index].row;
}

int VisualView::rowOfLine(int line) const
{
    return line >= 0 && line < int(m_lineToRow.size()) ? m_lineToRow[line] : 0;
}

int VisualView::spanForRow(const Row &r) const
{
    const int index = rowOfLine(r.firstLine);
    return index < int(m_rows.size()) ? m_rows[index].span : -1;
}

// ---------------------------------------------------------------------------
// Collapsing

namespace {

// How far the strip's chevron is from its label, and the label's room to the
// right of it (the part of the strip a click on collapses).
constexpr qreal stripGap = 6;
constexpr qreal openPad = 7; // Each side of the label of the Open button.
constexpr qreal stripLabelPad = 8;
// The heading's chevron is this far left of the text, centred in the margin.
constexpr qreal headingChevronOffset = 13;

} // namespace

folding::Fold VisualView::blockClass(int blockIndex)
{
    if (m_classesGeneration != m_model->parseGeneration()) {
        m_classes.clear();
        m_sections.clear();
        m_classesGeneration = m_model->parseGeneration();
    }
    if (blockIndex < 0 || blockIndex >= m_model->parsedBlockCount())
        return {};
    const auto found = m_classes.find(blockIndex);
    if (found != m_classes.end())
        return found->second;
    const folding::Fold fold = sectionAt(blockIndex) ? folding::Fold{FoldKind::Details, 0}
                                                     : folding::classify(m_model->parsedBlock(blockIndex));
    return m_classes.emplace(blockIndex, fold).first->second;
}

const VisualView::Sections &VisualView::sections() const
{
    if (m_foldableGeneration != m_model->parseGeneration()) {
        m_foldableGeneration = m_model->parseGeneration();
        m_foldable = {};
        m_foldable.list = folding::detailsSections(m_model->parsedBlocks());
        for (size_t i = 0; i < m_foldable.list.size(); ++i) {
            m_foldable.byFirst.emplace(m_foldable.list[i].first, int(i));
            if (m_foldable.list[i].last != m_foldable.list[i].first)
                m_foldable.ends.insert(m_foldable.list[i].last);
        }
        if (!m_foldable.list.empty()) {
            m_foldable.around.assign(m_model->parsedBlockCount(), 0);
            for (const folding::DetailsSection &section : m_foldable.list) {
                ++m_foldable.around[section.first];
                --m_foldable.around[section.last];
            }
            std::partial_sum(m_foldable.around.begin(), m_foldable.around.end(), m_foldable.around.begin());
        }
    }
    return m_foldable;
}

const folding::DetailsSection *VisualView::sectionAt(int blockIndex) const
{
    const Sections &all = sections();
    const auto found = all.byFirst.find(blockIndex);
    return found != all.byFirst.end() ? &all.list[found->second] : nullptr;
}

bool VisualView::isSummaryRow(int index) const
{
    if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered || m_rows[index].chip)
        return false;
    const MarkdownModel::Span *span = spanOf(*m_model, m_rows[index].span);
    return span && m_rows[index].row.firstLine == span->first && sectionAt(span->block >= 0 ? span->block : span->previous);
}

qreal VisualView::sectionIndent(int index) const
{
    const Sections &all = sections();
    if (all.around.empty() || index < 0 || index >= int(m_rows.size()))
        return 0;
    const auto &spans = m_model->spans();
    const auto after = [&](int block) { return block >= 0 && block < int(all.around.size()) ? all.around[block] : 0; };
    for (int s = qMin(m_rows[index].span, int(spans.size()) - 1); s >= 0; --s) {
        const int block = spans[s].block >= 0 ? spans[s].block : spans[s].previous;
        // (One just typed is where the block before it leaves off.)
        if (block < 0)
            continue;
        int depth = after(block);
        if (s == m_rows[index].span) {
            // A summary is not in the section it opens.
            const folding::DetailsSection *own = sectionAt(block);
            if (own && own->last != own->first)
                --depth;
        }
        return RenderedBlock::sectionIndent(depth);
    }
    return 0;
}

bool VisualView::isSectionEnd(int index) const
{
    if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered)
        return false;
    const MarkdownModel::Span *span = spanOf(*m_model, m_rows[index].span);
    return span && span->block >= 0 && span->block < m_model->parsedBlockCount() && sections().ends.contains(span->block)
           && m_model->parsedBlock(span->block).rest.empty();
}

// Where the `</summary>` of the section that starts on `line` is.
int VisualView::summaryEnd(int line, int last) const
{
    const QString source = m_model->sourceText(line, last);
    const qsizetype at = source.indexOf(QLatin1String("</summary"), 0, Qt::CaseInsensitive);
    const int start = document()->findBlockByNumber(line).position();
    return start + int(at < 0 ? source.size() : at);
}

bool VisualView::caretInSectionStart(int line, int last, const std::vector<int> &carets) const
{
    const QTextBlock end = document()->findBlockByNumber(last);
    const auto first = std::lower_bound(carets.begin(), carets.end(), document()->findBlockByNumber(line).position());
    if (first == carets.end() || *first >= end.position() + end.length())
        return false;
    const int after = summaryEnd(line, last) + int(qstrlen("</summary>"));
    return std::any_of(first, carets.end(), [&](int p) { return p > after && p < end.position() + end.length(); });
}

void VisualView::syncSections()
{
    // (The text as it was parsed: the blocks' lines are the document's.)
    if (m_sectionsGeneration == m_model->parseGeneration() || m_model->hasPendingEdits())
        return;
    m_sectionsGeneration = m_model->parseGeneration();
    const bool given = std::exchange(m_sectionsGiven, false);
    const std::vector<folding::DetailsSection> &list = sections().list;
    if (list.empty()) {
        m_knownSections.clear();
        return;
    }
    // Those known by where they start now; the others are new, and start as
    // the source says, as does one whose `open` was written or taken out.
    std::unordered_map<int, bool> known;
    for (const KnownSection &section : m_knownSections)
        known.emplace(section.anchor.blockNumber(), section.open);
    m_knownSections.clear();
    bool changed = false;
    for (const folding::DetailsSection &section : list) {
        const int line = int(m_model->parsedBlock(section.first).first_line);
        m_knownSections.push_back({QTextCursor(document()->findBlockByNumber(line)), section.open});
        const auto found = known.find(line);
        if (given || (found != known.end() && found->second == section.open))
            continue;
        if (section.open == (foldIndexAt(line) >= 0)) {
            if (section.open)
                removeFold(line);
            else
                addFold(line, FoldKind::Details);
            changed = true;
        }
    }
    if (changed) {
        m_rowsStale = true;
        m_blockRenderKeys.clear();
        resetRenders();
    }
}

const VisualView::Section &VisualView::sectionOf(int blockIndex)
{
    blockClass(blockIndex); // (Forgets the sections of an earlier parse.)
    const auto found = m_sections.find(blockIndex);
    if (found != m_sections.end())
        return found->second;
    const std::span<const core::Block> blocks = m_model->parsedBlocks();
    Section section;
    if (const folding::DetailsSection *own = sectionAt(blockIndex)) {
        section.end = own->last + 1;
        return m_sections.emplace(blockIndex, std::move(section)).first->second;
    }
    section.end = folding::sectionEnd(blocks, blockIndex, sections().list);
    section.hint = folding::sectionHintLine(blocks.subspan(blockIndex + 1, section.end - blockIndex - 1));
    return m_sections.emplace(blockIndex, std::move(section)).first->second;
}

int VisualView::foldIndexAt(int line) const
{
    for (size_t i = 0; i < m_folds.size(); ++i) {
        if (!m_folds[i].anchor.isNull() && m_folds[i].anchor.blockNumber() == line)
            return int(i);
    }
    return -1;
}

void VisualView::addFold(int line, FoldKind kind)
{
    // Not "keep position on insert": a line break typed at the start of the
    // first line pushes the cursor on with the block's text, not onto the
    // blank line it made.
    m_folds.push_back({QTextCursor(document()->findBlockByNumber(line)), kind});
}

void VisualView::removeFold(int line)
{
    if (const int i = foldIndexAt(line); i >= 0)
        m_folds.erase(m_folds.begin() + i);
}

void VisualView::foldRow(int line, FoldKind kind, bool folded)
{
    QList<int> starts{line};
    const int index = rowOfLine(line);
    if (index < int(m_rows.size()) && m_rows[index].row.firstLine == line && m_rows[index].lastSpan >= 0
        && rowsMatchModel()) {
        const auto &spans = m_model->spans();
        for (int s = m_rows[index].span + 1; s <= m_rows[index].lastSpan && s < int(spans.size()); ++s)
            starts.append(spans[s].first);
    }
    for (const int start : std::as_const(starts)) {
        removeFold(start);
        if (folded)
            addFold(start, kind);
    }
}

void VisualView::foldsChanged()
{
    // The renders are keyed by first line: a chip and its block share one.
    // The top of the view stays at the same source line.
    const Place kept = place();
    stopFollowing(); // (What is opened may push the end off the screen.)
    m_rowsStale = true;
    hideFigureBar();
    hideCodeBar();
    m_blockRenderKeys.clear();
    resetRenders();
    relayout();
    restorePlace(kept);
}

VisualView::FoldState VisualView::foldState() const
{
    FoldState state;
    for (const Fold &fold : m_folds) {
        if (!fold.anchor.isNull())
            state.push_back({fold.anchor.blockNumber(), fold.kind});
    }
    return state;
}

void VisualView::setFoldState(const FoldState &state, bool sections)
{
    m_folds.clear();
    m_startFoldsDue = false;
    // Sections not closed in it are open.
    m_sectionsGiven = sections;
    m_sectionsGeneration = -1;
    for (const auto &[line, kind] : state) {
        if (line >= 0 && line < document()->blockCount())
            addFold(line, kind);
    }
    foldsChanged();
}

void VisualView::collapseAllBlocks()
{
    collapseBlocks(true);
}

void VisualView::collapseBlocks(bool sections)
{
    QSet<int> folded;
    for (const Fold &fold : m_folds) {
        if (!fold.anchor.isNull())
            folded.insert(fold.anchor.blockNumber());
    }
    bool changed = false;
    for (const MarkdownModel::Span &span : m_model->spans()) {
        const int blockIndex = span.block >= 0 ? span.block : span.previous;
        if (blockIndex < 0 || folded.contains(span.first))
            continue;
        const FoldKind kind = blockClass(blockIndex).kind;
        if (isCollapsible(kind) || (sections && kind == FoldKind::Details)) {
            addFold(span.first, kind);
            changed = true;
        }
    }
    if (!changed)
        return;
    // (Called by rebuildRows when a document opens: it goes on to build them.)
    m_rowsStale = true;
    if (!m_startFoldsDue && m_showsParse && !m_standIn)
        foldsChanged();
}

void VisualView::expandAll()
{
    if (m_folds.empty())
        return;
    m_folds.clear();
    foldsChanged();
}

bool VisualView::setFolded(int line, bool folded)
{
    const int s = m_model->spanAt(line);
    if (s < 0 || m_model->spans()[s].first != line)
        return false;
    const MarkdownModel::Span &span = m_model->spans()[s];
    const FoldKind kind = blockClass(span.block >= 0 ? span.block : span.previous).kind;
    if (!isCollapsible(kind) && kind != FoldKind::Heading && kind != FoldKind::Details)
        return false;
    if (folded == (foldIndexAt(line) >= 0))
        return true;
    foldRow(line, kind, folded);
    foldsChanged();
    return true;
}

bool VisualView::isFolded(int line) const
{
    return foldIndexAt(line) >= 0;
}

void VisualView::toggleFoldAt(int line, FoldKind kind)
{
    foldRow(line, kind, foldIndexAt(line) < 0);
    foldsChanged();
}

void VisualView::revealCaret()
{
    // (A section may be about to start closed, see syncSections.)
    if (m_folds.empty() && m_sectionsGeneration == m_model->parseGeneration())
        return;
    m_revealPending = true;
    if (isVisible())
        rebuildRows();
    else
        m_rowsStale = true;
}

void VisualView::documentReset()
{
    m_folds.clear();
    m_startFoldsDue = true;
    m_knownSections.clear();
    m_sectionsGiven = false;
    m_sectionsGeneration = -1;
    m_rowsStale = true;
}

void VisualView::toggleSection(int index)
{
    const Row r = m_rows[index].row;
    const Render *render = rendered(r);
    if (!render)
        return;
    // The caret goes to the summary: a section it is in would open again.
    QTextCursor at(document());
    at.setPosition(document()->findBlockByNumber(r.firstLine).position()
                   + caretSourceOffset(render->block->renderedText(), render->source, 0));
    setTextCursor(at);
    toggleFoldAt(r.firstLine, FoldKind::Details);
}

bool VisualView::toggleSectionAtCaret()
{
    if (cursorCount() > 1 || textCursor().hasSelection() || m_tableSel.active || m_cellEditor)
        return false;
    const int position = textCursor().position();
    const int index = rowOfLine(document()->findBlock(position).blockNumber());
    if (!isSummaryRow(index))
        return false;
    const MarkdownModel::Span &span = m_model->spans()[m_rows[index].span];
    if (position > summaryEnd(span.first, span.last))
        return false;
    toggleSection(index);
    return true;
}

QString VisualView::foldHintAt(int line)
{
    const int index = rowOfLine(line);
    return index < int(m_rows.size()) && m_rows[index].folded ? m_rows[index].hint : QString();
}

qreal VisualView::stripHeightAt(int line)
{
    const int index = rowOfLine(line);
    const Render *render = index < int(m_rows.size()) && m_rows[index].row.rendered ? rendered(m_rows[index].row) : nullptr;
    return render && render->block ? render->block->stripHeight() : 0;
}

QString VisualView::chipTextAt(int line)
{
    const int index = rowOfLine(line);
    if (index >= int(m_rows.size()) || !m_rows[index].chip)
        return {};
    const Render *render = rendered(m_rows[index].row);
    return render ? render->chipLabel + QLatin1Char('\n') + render->chipDetail : QString();
}

void VisualView::setHoverLine(int line)
{
    m_hoverLine = line;
    m_hoverFold = false;
    viewport()->update();
}

VisualView::FoldSpot VisualView::foldSpotAt(const QPointF &point)
{
    // A strip's label and Open button: it is drawn over the space above
    // its block, which may be another row's.
    if (const std::optional<StripHit> strip = stripAt(point)) {
        const Render *render = memoized(m_rows[strip->index].row);
        FoldSpot spot;
        spot.line = m_rows[strip->index].row.firstLine;
        spot.top = strip->rowTop;
        if (openRect(render->block.get(), strip->rect).contains(point))
            spot.where = FoldSpot::Open;
        else if (stripLabelRect(strip->rect, render).contains(point))
            spot.where = FoldSpot::Strip;
        if (spot.where != FoldSpot::None)
            return spot;
    }
    QPointF origin;
    const int index = rowAtPoint(point, &origin);
    if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered || m_rows[index].span < 0)
        return {};
    const RowInfo &info = m_rows[index];
    const MarkdownModel::Span *found = spanOf(*m_model, info.span);
    if (!found)
        return {};
    const MarkdownModel::Span &span = *found;
    const int blockIndex = span.block >= 0 ? span.block : span.previous;
    // (The strip of a wide block stays where it is when the block slides.)
    const qreal left = origin.x() + wideOffset(index);
    const qreal top = origin.y();
    const Render *render = memoized(info.row);
    if (!render || !render->block)
        return {};
    const RenderedBlock *block = render->block.get();
    FoldSpot spot;
    spot.line = info.row.firstLine;
    spot.top = top;
    if (info.chip) {
        if (block->chipRect().translated(left, top).contains(point))
            spot.where = FoldSpot::Chip;
        return spot.where == FoldSpot::None ? FoldSpot() : spot;
    }
    if (isSummaryRow(index)) {
        // All of the summary's lines, but for its links.
        if (QRectF(left, top, textWidth(), block->summaryHeight()).contains(point)
            && block->anchorAt(point - QPointF(left, top)).isEmpty())
            spot.where = FoldSpot::Summary;
        return spot.where == FoldSpot::None ? FoldSpot() : spot;
    }
    if (blockClass(blockIndex).kind == FoldKind::Heading) {
        // The margin left of the heading's first line.
        const std::optional<QRectF> first = block->caretRect(0);
        const qreal height = first ? first->bottom() : bodyLineHeight();
        if (QRectF(left + block->indent() - sideMargin, top, sideMargin, height).contains(point)) {
            spot.where = FoldSpot::Chevron;
            return spot;
        }
    }
    return {};
}

QRect VisualView::foldSpotRect(int line)
{
    const std::optional<QPointF> origin = rowOrigin(line);
    if (!origin)
        return {};
    const int index = rowOfLine(line);
    if (index >= int(m_rows.size()))
        return {};
    const qreal left = origin->x() + wideOffset(index);
    const qreal top = origin->y();
    const RowInfo &info = m_rows[index];
    const Render *render = memoized(info.row);
    if (!render || !render->block)
        return {};
    const RenderedBlock *block = render->block.get();
    if (info.chip)
        return block->chipRect().translated(left, top).toAlignedRect();
    if (isSummaryRow(index))
        return QRectF(left, top, textWidth(), block->summaryHeight()).toAlignedRect();
    if (block->stripHeight() > 0) {
        const QRectF strip = stripRect(index, QPointF(left, top), block);
        return QRectF(strip.left(), strip.top(), 2 * stripLabelPad, strip.height()).toAlignedRect();
    }
    return QRectF(left + block->indent() - sideMargin, top, sideMargin, bodyLineHeight()).toAlignedRect();
}

bool VisualView::foldPressed(QMouseEvent *event)
{
    const FoldSpot spot = foldSpotAt(event->position());
    if (spot.where == FoldSpot::None)
        return false;
    // (Shift and a click select up to there.)
    if (spot.where == FoldSpot::Summary && (event->modifiers() & (Qt::ShiftModifier | Qt::AltModifier)))
        return false;
    closeCellEditor(TableCellEditor::Exit::Commit);
    clearTableSelection();
    setFocus(Qt::MouseFocusReason);
    event->accept();
    const int index = rowOfLine(spot.line);
    if (index >= int(m_rows.size()))
        return true;
    if (spot.where == FoldSpot::Open) {
        openWideBlock(m_rows[index].row);
        return true;
    }
    if (spot.where == FoldSpot::Summary) {
        toggleSection(index);
        return true;
    }
    const MarkdownModel::Span *span = spanOf(*m_model, m_rows[index].span);
    if (!span)
        return true;
    // (A fold of the heading stays at its first line whatever its rows.)
    toggleFoldAt(spot.line, blockClass(span->block >= 0 ? span->block : span->previous).kind);
    return true;
}

void VisualView::paintStrip(QPainter &painter, const RenderedBlock *block, const Render *render, const QRectF &rect)
{
    const qreal height = block->stripHeight();
    // Over the space above the block, and over its top edge where that
    // space is lower than the strip: the view's background under the label
    // keeps it readable there.
    m_paintedStrip = stripLabelRect(rect, render);
    painter.fillRect(m_paintedStrip, theme::color(theme::Role::editor));
    RenderedBlock::paintChevron(painter, QPointF(rect.left() + stripLabelPad / 2 + 1, rect.top() + height / 2), true,
                                theme::color(theme::Role::text));
    painter.save();
    painter.setFont(renderContext().font);
    // Wide tables and equations (read mode) get an "Open" button at the right end.
    const QRectF open = openRect(block, rect);
    const qreal labelRight = open.isEmpty() ? rect.right() : open.left() - stripGap;
    RenderedBlock::drawSecondaryText(painter,
                                     QRectF(rect.left() + stripLabelPad + stripGap, rect.top(),
                                            labelRight - rect.left() - stripLabelPad - stripGap, height),
                                     Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, render->chipLabel);
    if (!open.isEmpty()) {
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath box;
        box.addRoundedRect(open.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        painter.fillPath(box, theme::color(theme::Role::surface));
        painter.setPen(theme::color(theme::Role::divider));
        painter.drawPath(box);
        painter.setPen(theme::color(theme::Role::text));
        painter.drawText(open, Qt::AlignCenter | Qt::TextSingleLine, tr("Open"));
    }
    painter.restore();
}

qreal VisualView::roomAbove(int index)
{
    // The space the rows above carry under them, back to the nearest one
    // that shows something (or the view's top margin over the first block).
    qreal room = 0;
    for (int i = index - 1; i >= 0; --i) {
        room += spaceUnderRow(i);
        if (!isSpacerRow(i))
            return room;
    }
    return room + topMargin;
}

QRectF VisualView::stripRect(int index, const QPointF &rowTopLeft, const RenderedBlock *block)
{
    const qreal height = block->stripHeight();
    // Over the space above, its bottom on the block's top if it fits there;
    // never higher than that space (the block above's text, or the top of
    // the view or read column, is there).
    qreal top = rowTopLeft.y() - qMin(height, roomAbove(index));
    if (readActive())
        top = qMax<qreal>(top, readLayout().top);
    return QRectF(rowTopLeft.x() + block->indent(), top, textWidth() - block->indent(), height);
}

QRectF VisualView::stripLabelRect(const QRectF &strip, const Render *render)
{
    const qreal width = 2 * stripLabelPad + stripGap + QFontMetricsF(renderContext().font).horizontalAdvance(render->chipLabel);
    return QRectF(strip.left(), strip.top(), qMin(width, strip.width()), strip.height());
}

std::optional<VisualView::StripHit> VisualView::stripAt(const QPointF &point)
{
    // The strip is over its block's top: the row at the point, or one a
    // strip's height below it.
    const qreal reach = RenderedBlock::stripHeight(renderContext());
    for (const qreal dy : {0.0, reach}) {
        QPointF origin;
        const int index = rowAtPoint(point + QPointF(0, dy), &origin);
        if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered || m_rows[index].span < 0
            || m_rows[index].chip)
            continue;
        const RowInfo &info = m_rows[index];
        const MarkdownModel::Span *span = spanOf(*m_model, info.span);
        if (!span || span->first != info.row.firstLine)
            continue;
        const Render *render = memoized(info.row);
        if (!render || !render->block || render->block->stripHeight() <= 0)
            continue;
        // (A wide block slides under its strip, which stays.)
        const QPointF topLeft(origin.x() + wideOffset(index), origin.y());
        const QRectF rect = stripRect(index, topLeft, render->block.get());
        if (rect.contains(point))
            return StripHit{index, rect, topLeft.y()};
    }
    return std::nullopt;
}

QRectF VisualView::openRect(const RenderedBlock *block, const QRectF &rect)
{
    // (A wide diagram opens in the picture viewer, as any diagram does.)
    if (!readActive() || block->stripHeight() <= 0 || block->contentWidth() <= textWidth() || block->pictureDrawing())
        return {};
    const qreal width = QFontMetricsF(renderContext().font).horizontalAdvance(tr("Open")) + 2 * openPad;
    return QRectF(rect.right() - width, rect.top() + 1, width, block->stripHeight() - 2);
}

QRect VisualView::readOpenRect(int line)
{
    const int index = rowOfLine(line);
    const std::optional<QPointF> origin = rowOrigin(line);
    const RenderedBlock *block = index < int(m_rows.size()) && m_rows[index].row.rendered
                                     ? renderedForRow(m_rows[index].row)
                                     : nullptr;
    if (!origin || !block)
        return {};
    return openRect(block, stripRect(index, QPointF(origin->x() + wideOffset(index), origin->y()), block)).toAlignedRect();
}

QString VisualView::headingBefore(int line)
{
    // The nearest heading above the block (its own section's, if it has one).
    const int row = rowOfLine(line);
    const int below = row < int(m_rows.size()) ? m_rows[row].span : -1;
    for (int s = qMin(below, int(m_model->spans().size())) - 1; s >= 0; --s) {
        const MarkdownModel::Span &span = m_model->spans()[s];
        const int blockIndex = span.block >= 0 ? span.block : span.previous;
        if (blockIndex < 0 || blockClass(blockIndex).kind != FoldKind::Heading)
            continue;
        static const QRegularExpression marks(QStringLiteral("^\\s{0,3}#{1,6}\\s+|\\s+#+\\s*$"));
        QString text = document()->findBlockByNumber(span.first).text();
        text.remove(marks);
        text = text.trimmed();
        if (!text.isEmpty())
            return text;
    }
    return {};
}

bool VisualView::openWideBlock(const Row &r)
{
    const RenderedBlock *shown = readActive() && r.rendered ? renderedForRow(r) : nullptr;
    if (!shown || shown->contentWidth() <= textWidth())
        return false;
    // The block again, at its natural width, for a viewer of its own (which
    // outlives this render, and the view's cache of them).
    const int index = spanForRow(r);
    const auto &spans = m_model->spans();
    if (index < 0 || index >= int(spans.size()) || spans[index].block < 0)
        return false;
    const MarkdownModel::Span &span = spans[index];
    RenderContext ctx = renderContext();
    ctx.overflow = true;
    ctx.width = std::ceil(shown->contentWidth() - shown->indent());
    ctx.picturesLater = false; // (Never rendered again.)
    // (A shared hold: make() is copied about, and takes it once.)
    auto own = std::make_shared<std::unique_ptr<RenderedBlock>>(
        RenderedBlock::create(m_model->parsedBlock(span.block), m_model->sourceText(span.first, span.last), ctx));
    if ((*own)->contentSize().isEmpty())
        return false;
    const bool equation = shown->kind() == RenderedBlock::Kind::Image;
    const QString what = equation ? tr("equation") : tr("table");
    const QString heading = headingBefore(r.firstLine);
    const QString title = heading.isEmpty() ? what : tr("%1 \u2014 %2").arg(heading, what);
    ItemRequest request;
    request.kind = equation ? ItemRequest::Kind::Equation : ItemRequest::Kind::Table;
    request.firstLine = span.first;
    request.lastLine = span.last;
    request.make = [own, title](QWidget *parent) -> QDialog * {
        return *own ? new BlockViewer(std::move(*own), title, parent) : nullptr;
    };
    request.refresh = [self = QPointer<VisualView>(this), kind = request.kind](QDialog *viewer, const QString &,
                                                                              int first, int last) {
        return self ? self->refreshItem(viewer, kind, QString(), false, first, last) : ItemRefresh();
    };
    showItem(request);
    return true;
}

void VisualView::showItem(const ItemRequest &request)
{
    if (m_itemHandler && m_itemHandler(request))
        return;
    // Closes itself; the window is the parent so it stays on top of this tab.
    if (QDialog *viewer = request.make(window()))
        viewer->show();
}

ItemRefresh VisualView::refreshItem(QDialog *viewer, ItemRequest::Kind kind, const QString &picture, bool set,
                                    int first, int last)
{
    const auto shownAt = [](int from, int to) { return ItemRefresh{ItemRefresh::Status::Shown, from, to}; };
    // The item's lines may hold more blocks than the item's now (text typed
    // just before it): its block is looked for among them.
    const int from = m_model->spanAt(first);
    const int to = m_model->spanAt(last);
    const auto &spans = m_model->spans();
    if (from < 0 || to < from || to >= int(spans.size()))
        return {};
    RenderContext ctx = context();
    ctx.picturesLater = false;
    // A diagram not drawn yet is drawn on a worker, as for the rows, never
    // here on the GUI thread: the block is pending meanwhile, and the
    // viewer keeps what it shows until it is in (ItemRefresh::Pending).
    const auto render = [&](const MarkdownModel::Span &span) -> std::unique_ptr<RenderedBlock> {
        if (span.block < 0)
            return nullptr;
        return RenderedBlock::create(m_model->parsedBlock(span.block), m_model->sourceText(span.first, span.last), ctx);
    };

    if (auto *blockViewer = qobject_cast<BlockViewer *>(viewer)) {
        // A table or an equation, at its natural width (as openWideBlock).
        ctx.overflow = true;
        for (int s = from; s <= to; ++s) {
            std::unique_ptr<RenderedBlock> shown = render(spans[s]);
            const bool fits = shown
                              && (kind == ItemRequest::Kind::Equation
                                      ? shown->kind() == RenderedBlock::Kind::Image && !shown->pictureDrawing()
                                      : shown->tableGrid() != nullptr);
            if (!fits)
                continue;
            ctx.width = std::ceil(shown->contentWidth());
            std::unique_ptr<RenderedBlock> own = render(spans[s]);
            if (own->contentSize().isEmpty())
                return {};
            blockViewer->setBlock(std::move(own));
            return shownAt(spans[s].first, spans[s].last);
        }
        return {};
    }
    auto *imageViewer = qobject_cast<ImageViewer *>(viewer);
    if (!imageViewer)
        return {};
    const auto keyOf = [](const RenderedBlock::Picture &p) { return p.path.isEmpty() ? p.url : p.path; };
    // A file the viewer shows as it is now is not read again: every reparse
    // of the paragraph (each key typed in it) comes here, and reading a large
    // picture takes a tenth of a second.
    const std::vector<ImageViewer::Entry> &shown = imageViewer->pictures();
    const auto entryOf = [&shown](const RenderedBlock &block, const RenderedBlock::Picture &p) {
        if (const auto formula = block.formula(-1); formula && !formula->shapes->pending)
            return formulaEntry(*formula);
        const QString version = RenderedBlock::pictureVersion(p);
        const auto same = std::find_if(shown.begin(), shown.end(), [&version](const ImageViewer::Entry &e) {
            return !version.isEmpty() && e.version == version && !e.image.isNull();
        });
        return ImageViewer::Entry{same != shown.end() ? same->image : block.pictureImage(p), p.title,
                                  drawInto(block.pictureDrawing()), block.pictureDrawingSize(), version};
    };
    std::vector<ImageViewer::Entry> entries;
    std::optional<std::pair<int, int>> lines;
    const auto shownLines = [&lines] { return ItemRefresh{ItemRefresh::Status::Shown, lines->first, lines->second}; };
    // One picture: the one asked for by its file or address (or a diagram's
    // or an equation's own); else the only one of its kind there (its file
    // was renamed).
    std::optional<ImageViewer::Entry> only;
    QString onlyKey;
    int candidates = 0;
    for (int s = from; s <= to; ++s) {
        const std::shared_ptr<const RenderedBlock> block = render(spans[s]);
        if (!block)
            continue;
        // Only what the item is made of holds it up: a diagram or remote
        // picture still coming, next to it, does not. (A diagram not drawn
        // yet is no picture of its own kind yet: known by its source.)
        const bool drawing = spans[s].block >= 0
                             && folding::diagramLanguage(m_model->parsedBlock(spans[s].block))
                                    != folding::DiagramLanguage::None;
        if (block->hasPendingMath() && kind == ItemRequest::Kind::Equation) {
            return {ItemRefresh::Status::Pending, 0, 0, QString(),
                    std::make_shared<QList<std::shared_ptr<void>>>(block->mathWanted())};
        }
        if (block->hasPendingOther() && (set || (kind == ItemRequest::Kind::Diagram) == drawing)
            && (kind == ItemRequest::Kind::Figure || kind == ItemRequest::Kind::Diagram))
            return {ItemRefresh::Status::Pending, 0, 0, QString(), block->diagramWanted()};
        if (picture.startsWith(QLatin1String("vn-formula:"))) {
            // A formula in the text of a paragraph or a cell.
            const std::optional<RenderedBlock::Formula> formula = formulaOfKey(*block, picture);
            if (!formula)
                continue;
            ImageViewer::Entry entry = formulaEntry(*formula);
            if (entry.image.isNull())
                continue;
            imageViewer->setPictures({std::move(entry)}, 0);
            ItemRefresh shown = shownAt(spans[s].first, spans[s].last);
            shown.picture = formulaKey(*formula);
            return shown;
        }
        if (set) {
            const std::vector<RenderedBlock::Picture> pictures = block->pictures();
            for (const RenderedBlock::Picture &p : pictures) {
                // (Of several, each is read when it is shown.)
                if (pictures.size() > 1 || groupOfBlock(spans[s].block)) {
                    if (!block->pictureOwnSize(p).isEmpty())
                        entries.push_back(pictureEntry(block, p, true));
                    continue;
                }
                if (ImageViewer::Entry entry = entryOf(*block, p); !entry.image.isNull())
                    entries.push_back(std::move(entry));
            }
            lines = std::pair(lines ? lines->first : spans[s].first, spans[s].last);
            continue;
        }
        const bool own = block->kind() == RenderedBlock::Kind::Image;
        const bool diagram = block->pictureDrawing() != nullptr;
        if (own != (kind != ItemRequest::Kind::Figure) || (own && diagram != (kind == ItemRequest::Kind::Diagram)))
            continue;
        for (const RenderedBlock::Picture &p : block->pictures()) {
            ImageViewer::Entry entry = entryOf(*block, p);
            if (entry.image.isNull())
                continue;
            if (keyOf(p) == picture) {
                imageViewer->setPictures({std::move(entry)}, 0);
                ItemRefresh shown = shownAt(spans[s].first, spans[s].last);
                shown.picture = picture;
                return shown;
            }
            if (++candidates == 1) {
                only = std::move(entry);
                onlyKey = keyOf(p);
                lines = std::pair(spans[s].first, spans[s].last);
            }
        }
    }
    if (!set && candidates == 1) {
        imageViewer->setPictures({std::move(*only)}, 0);
        // It is that picture now: asked for again by its new name, it is
        // this item (ItemTab::find).
        ItemRefresh shown = shownLines();
        shown.picture = onlyKey;
        return shown;
    }
    if (entries.empty())
        return {};
    imageViewer->setPictures(std::move(entries), imageViewer->index());
    return lines ? shownLines() : ItemRefresh();
}

void VisualView::paintHeadingMarks(QPainter &painter, const RowInfo &info, const RenderedBlock *block,
                                   const QRectF &rect)
{
    // The chevron shows when the pointer is over the heading; a folded
    // heading always has one.
    if (info.folded || info.row.firstLine == m_hoverLine) {
        const std::optional<QRectF> first = block->caretRect(0);
        const qreal y = rect.top() + (first ? first->center().y() : bodyLineHeight() / 2);
        RenderedBlock::paintChevron(painter, QPointF(rect.left() + block->indent() - headingChevronOffset, y), !info.folded,
                                    theme::color(theme::Role::text));
    }
    if (!info.folded || info.hint.isEmpty())
        return;
    const std::optional<QRectF> last = block->lastLineRect();
    if (!last)
        return;
    QFont font = renderContext().font;
    font.setBold(false);
    painter.save();
    painter.setFont(font);
    const qreal x = rect.left() + last->right() + 8;
    const QFontMetricsF metrics(font);
    const QString text = metrics.elidedText(info.hint, Qt::ElideRight, rect.right() - x);
    if (!text.isEmpty())
        RenderedBlock::drawSecondaryText(painter, QRectF(x, rect.top() + last->top(), rect.right() - x, last->height()),
                                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, text);
    painter.restore();
}

// ---------------------------------------------------------------------------
// Rendering

const RenderContext &VisualView::renderContext()
{
    const qreal width = textWidth();
    const qreal figureHeight = figureBoxHeight();
    if (!m_contextValid || m_contextFrame != m_frame || m_contextRevision != m_model->revision()
        || m_contextWidth != width || m_contextOverflow != readActive() || m_context.justify != justifyMode()
        || m_context.devicePixelRatio != devicePixelRatioF()
        || m_contextFigureHeight != figureHeight || m_contextFigureRevision != m_figureRevision) {
        m_context = context();
        // (The figures' box and sizes are the key's part for every block: see renderKey.)
        m_contextKey = renderKey(m_context, core::BlockKind::Html, QString())
                       + QStringLiteral("|fig:%1:%2:%3")
                             .arg(int(m_context.figureWidth))
                             .arg(int(m_context.figureHeight))
                             .arg(m_figureRevision);
        m_contextFigureHeight = figureHeight;
        m_contextFigureRevision = m_figureRevision;
        m_contextFrame = m_frame;
        m_contextRevision = m_model->revision();
        m_contextWidth = width;
        m_contextOverflow = readActive();
        m_contextValid = true;
    }
    return m_context;
}

QFont VisualView::bodyFont() const
{
    // Body text follows the "text font" setting, scaled with the editor's zoom.
    const qreal zoom = font().pointSizeF() / theme::editorFont().pointSizeF();
    QFont body = theme::textFont();
    body.setPointSizeF(body.pointSizeF() * zoom);
    return body;
}

// The height Qt takes a proportional line height of: the font's ascent,
// descent and leading, rounded up (as BlockRenderer's lineGap has it).
static qreal proportionBase(const QFont &font)
{
    const QFontMetricsF metrics(font);
    return qCeil(metrics.ascent() + metrics.descent() + metrics.leading());
}

qreal VisualView::bodyLineHeightRatio(const QFont &font) const
{
    // The setting counts the font size (as in VS Code), but rendered text
    // takes its line height as a share of the font's own line height: the
    // share that makes a line round(size x factor) pixels high.
    const int pixels = QFontInfo(font).pixelSize();
    const qreal base = proportionBase(font);
    const qreal factor = Settings::instance().value(key::textLineHeight).toDouble();
    return pixels > 0 && base > 0 ? qRound(pixels * factor) / base : factor;
}

qreal VisualView::bodyLineHeight() const
{
    // What a line of a rendered paragraph takes (the editor's font and
    // spacing have no say in the rendered view): the factor times the font
    // size, as the rendered text's line height has it (see context()).
    const QFont font = bodyFont();
    return proportionBase(font) * bodyLineHeightRatio(font);
}

// How many pixels Qt makes of a point of text in `font` (a 72 pt copy has as
// many pixels as the screen has to a point, whole: 96 dpi gives 96), drawn
// as large as at 96 dpi where the screen takes a point as a pixel, as the
// view's own text is (theme::screenPointScale).
static qreal pixelsPerPoint(QFont font)
{
    font.setPointSizeF(72);
    return QFontInfo(font).pixelSize() / 72.0 * theme::screenPointScale();
}

justify::Mode VisualView::justifyMode() const
{
    // (Asked for every row painted: the setting is read when it changes.)
    if (m_justify == Justify::Off || (m_justify == Justify::Columns && !readActive()))
        return justify::Mode::Off;
    // Where text is edited, no line above the caret may change.
    return isReadOnly() ? justify::Mode::Paragraph : justify::Mode::Lines;
}

void VisualView::readJustifySetting()
{
    const QString value = Settings::instance().text(key::justifyText);
    m_justify = value == u"off" ? Justify::Off : value == u"everywhere" ? Justify::Everywhere : Justify::Columns;
}

RenderContext VisualView::context() const
{
    RenderContext ctx;
    ctx.baseDirectory = m_baseDirectory;
    ctx.codeFont = font();
    ctx.font = bodyFont();
    ctx.lineHeight = bodyLineHeightRatio(ctx.font);
    ctx.codeLineHeight = Settings::instance().value(key::lineSpacing).toDouble();
    ctx.width = textWidth();
    ctx.devicePixelRatio = devicePixelRatioF();
    ctx.mermaidTheme = Settings::instance().text(key::mermaidTheme);
    ctx.diagramFontSize = Settings::instance().number(key::diagramFontSize) * pixelsPerPoint(ctx.font);
    // A diagram wider than the column is not shrunk past the point where its
    // text is smaller than the text size the user set; or, automatic, than
    // footnotes (0.9 of body text, as the renderer sizes them: the smallest
    // text the view draws). It scrolls sideways instead.
    // (The view's font is the setting's times the zoom and, where the screen
    // takes a point as a pixel, times theme::screenPointScale.)
    if (const qreal base = theme::editorFont().pointSizeF() * theme::screenPointScale(); base > 0 && font().pointSizeF() > 0)
        ctx.diagramZoom = font().pointSizeF() / base;
    ctx.diagramTextFloor = ctx.diagramFontSize > 0 ? ctx.diagramFontSize * ctx.diagramZoom
                                                   : 0.9 * QFontInfo(ctx.font).pixelSize();
    ctx.allowRemoteImages = remoteImagesAllowed();
    ctx.pictures.allowRare = m_model->rareImagesAllowed();
    if (!ctx.pictures.allowRare && Settings::instance().text(key::rareImages) == u"ask") {
        ctx.pictures.blocked = [model = QPointer<MarkdownModel>(m_model)] {
            if (model)
                Q_EMIT model->rareImageBlocked();
        };
    }
    ctx.figureWidth = qMin(ctx.width, figureColumns * QFontMetricsF(ctx.font).averageCharWidth());
    ctx.figureHeight = figureBoxHeight();
    ctx.overflow = readActive();
    ctx.justify = justifyMode();
    ctx.picturesLater = true; // (The view renders pending blocks again.)
    return ctx;
}

VisualView::LongBox &VisualView::longBox(int blockIndex)
{
    if (m_longBoxesGeneration != m_model->parseGeneration()) {
        m_longBoxes.clear();
        m_longBoxesGeneration = m_model->parseGeneration();
    }
    return m_longBoxes[blockIndex];
}

// Whether a block of the parse is a list long enough to show an item a row
// (itemRows looks closer). Remembered for the parse: the rows are made again
// after every edit, and reading every block's HTML for it took milliseconds
// in a large document.
bool VisualView::mayBeLongList(int blockIndex)
{
    if (m_mayBeListsGeneration != m_model->parseGeneration()) {
        m_mayBeLists.assign(size_t(m_model->parsedBlockCount()), -1);
        m_mayBeListsGeneration = m_model->parseGeneration();
    }
    if (blockIndex < 0 || size_t(blockIndex) >= m_mayBeLists.size())
        return false;
    signed char &known = m_mayBeLists[size_t(blockIndex)];
    if (known < 0) {
        const core::Block &block = m_model->parsedBlock(blockIndex);
        const std::string_view html(block.html.data(), block.html.size());
        known = block.kind == core::BlockKind::Html && (startsWith(html, 0, "<ul") || startsWith(html, 0, "<ol"))
                && (int(block.last_line - block.first_line) + 1 >= itemRowsMinItems || int(html.size()) >= itemRowsMinHtml);
    }
    return known;
}

bool VisualView::madeInParts(int s)
{
    const MarkdownModel::Span &span = m_model->spans()[s];
    const int blockIndex = span.block >= 0 ? span.block : span.previous;
    if (blockIndex < 0 || span.last - span.first < RenderedBlock::partLines)
        return false;
    QTextDocument *doc = document();
    const QTextBlock last = doc->findBlockByNumber(qMin(span.last, doc->blockCount() - 1));
    // As long as sourceText(span.first, span.last).
    const qsizetype chars = last.position() + last.length() - 1 - doc->findBlockByNumber(span.first).position();
    const core::Block &block = m_model->parsedBlock(blockIndex);
    // A parsed block's lines are its own until the next parse; a stand-in's
    // were edited since.
    if (span.block < 0)
        return RenderedBlock::isLongCodeBox(block, chars);
    LongBox &box = longBox(blockIndex);
    if (box.parts == -1)
        box.parts = RenderedBlock::isLongCodeBox(block, chars);
    return box.parts == 1;
}

const VisualView::ListItems &VisualView::parsedItems(int blockIndex)
{
    if (m_listItemsGeneration != m_model->parseGeneration()) {
        m_listItems.clear();
        m_irregularLists.clear();
        m_itemMemo.clear();
        m_listItemsGeneration = m_model->parseGeneration();
    }
    std::shared_ptr<const ListItems> &items = m_listItems[blockIndex];
    if (!items) {
        const core::Block &block = m_model->parsedBlock(blockIndex);
        items = std::make_shared<const ListItems>(ListItems::split({block.html.data(), block.html.size()}));
    }
    return *items;
}

void VisualView::irregularItem(int blockIndex)
{
    if (m_listItemsGeneration != m_model->parseGeneration() || m_irregularLists.contains(blockIndex))
        return;
    m_irregularLists.insert(blockIndex);
    // Not under the paint or layout asking for the item: once it is done.
    QTimer::singleShot(0, this, [this] {
        m_rowsStale = true;
        relayout();
    });
}

const VisualView::ItemRow *VisualView::itemOfRow(int index) const
{
    if (index < 0 || index >= int(m_rows.size()) || m_rows[index].item < 0)
        return nullptr;
    return &m_itemRows[m_rows[index].item];
}

int VisualView::neighbourItem(int index, int direction) const
{
    const ItemRow *item = itemOfRow(index);
    const ItemRow *other = itemOfRow(index + direction);
    return item && other && other->list == item->list ? index + direction : -1;
}

void VisualView::setItemRowsEnabled(bool on)
{
    itemRowsEnabled = on;
}

QString VisualView::itemMarkerAt(int line)
{
    const int index = rowOfLine(line);
    const ItemRow *item = itemOfRow(index);
    if (!item || m_rows[index].row.firstLine != line || !m_itemLists[item->list].markers)
        return {};
    const ItemList &list = m_itemLists[item->list];
    return list.ordered ? QString::number(list.start + item->index) + u'.' : QStringLiteral("\u2022");
}

bool VisualView::itemRows(int s, int line, int last)
{
    if (!itemRowsEnabled)
        return false;
    const MarkdownModel::Span &span = m_model->spans()[s];
    const int blockIndex = span.block >= 0 ? span.block : span.previous;
    // Quick for the blocks that are not long lists.
    if (!mayBeLongList(blockIndex))
        return false;
    const core::Block &block = m_model->parsedBlock(blockIndex);
    const std::string_view html(block.html.data(), block.html.size());
    const ListItems &parsed = parsedItems(blockIndex);
    const int n = int(parsed.items.size());
    if (!parsed.ok || n < 2 || (n < itemRowsMinItems && int(html.size()) < itemRowsMinHtml)
        || m_irregularLists.contains(blockIndex))
        return false;

    ItemList list;
    list.ordered = parsed.ordered;
    list.start = parsed.start;
    list.block = blockIndex;
    const int listIndex = int(m_itemLists.size());
    std::vector<ItemRow> items;
    std::vector<int> firsts; // The first line of each item now.
    const int parsedFirst = int(block.first_line);
    const auto addParsed = [&](int k, int shift) {
        const ListItems::Item &item = parsed.items[k];
        items.push_back({listIndex, int(items.size()), item.from, item.to, item.line, parsedFirst + item.line, -1, k});
        firsts.push_back(parsedFirst + item.line + shift);
    };
    int plain = 0;
    if (span.block >= 0) {
        if (parsedFirst != line)
            return false;
        for (int k = 0; k < n; ++k)
            addParsed(k, 0);
        plain = parsed.plainBefore[n];
    } else {
        // Edited since the parse: the runs of items the edits touched are
        // parsed again (each alone, as a list of its own), the others are as
        // parsed, moved by the lines added or taken before them.
        const auto itemEnd = [&](int k) {
            return k + 1 < n ? parsedFirst + parsed.items[k + 1].line - 1 : int(block.last_line);
        };
        const bool known = m_editsKnown && m_editsGeneration == m_model->parseGeneration();
        std::vector<char> dirty(n, !known);
        std::vector<int> shifts(n, 0); // An item's lines now, from the parse's.
        if (known) {
            size_t r = 0;
            int shift = 0;
            for (int k = 0; k < n; ++k) {
                while (r < m_editRanges.size() && m_editRanges[r].last < parsedFirst + parsed.items[k].line)
                    shift += m_editRanges[r++].delta();
                shifts[k] = shift;
                dirty[k] = r < m_editRanges.size() && m_editRanges[r].first <= itemEnd(k);
            }
            // Lines edited next to the list may have joined it.
            if (parsedFirst + shifts[0] != line)
                dirty[0] = true;
            if (itemEnd(n - 1) + shifts[n - 1] != last)
                dirty[n - 1] = true;
        }
        QTextDocument *doc = document();
        const MarkerKind kind = markerKind(doc->findBlockByNumber(line).text());
        if (!kind.valid)
            return false;
        int plainLive = 0;
        for (int k = 0; k < n;) {
            if (!dirty[k]) {
                addParsed(k, shifts[k]);
                ++k;
                continue;
            }
            int end = k;
            while (end + 1 < n && dirty[end + 1])
                ++end;
            const int from = k == 0 ? line : parsedFirst + parsed.items[k].line + shifts[k];
            const int to = end == n - 1 ? last : parsedFirst + parsed.items[end + 1].line + shifts[end + 1] - 1;
            if (from > to || to > last)
                return false;
            // At the list's start, nothing must run into it.
            if (k == 0 && line > 0 && !isBlank(doc->findBlockByNumber(line - 1).text()))
                return false;
            const rust::Vec<core::Block> &blocks = liveBlocks(m_model->sourceText(from, to));
            if (blocks.size() != 1 || blocks[0].first_line != 0)
                return false;
            const core::Block &again = blocks[0];
            const std::string_view liveHtml(again.html.data(), again.html.size());
            const ListItems live = ListItems::split(liveHtml);
            if (!live.ok || (live.ordered != parsed.ordered && !(k == 0 && end == n - 1)))
                return false;
            // They and the item after them must be items of the list: the
            // same bullet (or number delimiter) and indentation.
            for (const ListItems::Item &item : live.items) {
                if (markerKind(doc->findBlockByNumber(from + item.line).text()) != kind)
                    return false;
            }
            if (end < n - 1 && markerKind(doc->findBlockByNumber(to + 1).text()) != kind)
                return false;
            if (k == 0) {
                list.ordered = live.ordered;
                list.start = live.start;
            }
            ItemList::Live group;
            group.html = QByteArray(liveHtml.data(), qsizetype(liveHtml.size()));
            for (const auto &tex : again.inline_math)
                group.math.push_back(QString::fromUtf8(tex.data(), qsizetype(tex.size())));
            for (const ListItems::Item &item : live.items) {
                items.push_back({listIndex, int(items.size()), item.from, item.to, item.line, item.line,
                                 int(list.live.size()), -1});
                firsts.push_back(from + item.line);
            }
            list.live.push_back(std::move(group));
            plainLive += live.plainBefore.back();
            k = end + 1;
        }
        for (int k = 0; k < n; ++k)
            plain += !dirty[k] && !parsed.items[k].task;
        plain += plainLive;
    }
    // The items' lines cover the span's, in order.
    if (firsts.front() != line)
        return false;
    for (size_t k = 1; k < firsts.size(); ++k) {
        if (firsts[k] <= firsts[k - 1] || firsts[k] > last)
            return false;
    }
    list.markers = plain > 0;
    for (size_t k = 0; k < items.size(); ++k) {
        const int from = firsts[k];
        const int to = k + 1 < firsts.size() ? firsts[k + 1] - 1 : last;
        for (int l = from; l <= to; ++l)
            m_lineToRow[l] = int(m_rows.size());
        m_rows.push_back({{from, to, true}, s, int(m_itemRows.size())});
        m_itemRows.push_back(items[k]);
    }
    m_itemLists.push_back(std::move(list));
    m_itemSpans.insert(s);
    return true;
}

VisualView::Render VisualView::itemRender(const ItemRow &item, const QString &source, const RenderContext &ctx,
                                          FigureIndex::Place place)
{
    const ItemList &list = m_itemLists[item.list];
    const ListItems::Item range{item.from, item.to, item.line, false};
    QStringList math;
    QString html;
    if (item.live >= 0) {
        const ItemList::Live &live = list.live[item.live];
        html = ListItems::itemHtml({live.html.constData(), size_t(live.html.size())}, range, item.taskBase, list.ordered,
                                   [&](int i) { return i < int(live.math.size()) ? live.math[i] : QString(); }, &math);
    } else {
        const core::Block &block = m_model->parsedBlock(list.block);
        html = ListItems::itemHtml({block.html.data(), block.html.size()}, range, item.taskBase, list.ordered,
                                   [&](int i) {
                                       return i < int(block.inline_math.size())
                                                  ? QString::fromUtf8(block.inline_math[i].data(),
                                                                      qsizetype(block.inline_math[i].size()))
                                                  : QString();
                                   },
                                   &math);
    }
    if (m_figureScales.isEmpty())
        return itemRender(html, math, source, ctx);
    const QByteArray utf8 = html.toUtf8();
    return itemRender(html, math, source, contextWith(ctx, figures::findInHtml({utf8.constData(), size_t(utf8.size())}), place));
}

VisualView::Render VisualView::itemRender(const QString &html, const QStringList &math, const QString &source,
                                          const RenderContext &ctx)
{
    // Keyed by both: an item's rendering is its HTML's (which holds what
    // the parse of the whole document resolved), its mapping to the text
    // the source's.
    QString made = html;
    for (const QString &tex : math)
        made += u'\x1f' + tex;
    const QString key = renderKey(ctx, core::BlockKind::Html, source)
                        + QStringLiteral("|item:%1:%2").arg(made.size()).arg(qHash(made));
    const Render *hit = m_cache.object(key);
    if (hit && hit->source == source && hit->html == made)
        return *hit;
    core::Block block{};
    block.kind = core::BlockKind::Html;
    const QByteArray utf8 = html.toUtf8();
    block.html = rust::String(utf8.constData(), size_t(utf8.size()));
    for (const QString &tex : math) {
        const QByteArray bytes = tex.toUtf8();
        block.inline_math.push_back(rust::String(bytes.constData(), size_t(bytes.size())));
    }
    const std::shared_ptr<RenderedBlock> created(RenderedBlock::createItem(block, source, ctx));
    const int cost = created->cost() + int((source.size() + made.size()) / 512);
    ++m_renderCount;
    Render memo{source, key, created, core::BlockKind::Html, cost, true, 0, made};
    if (created->isPending())
        trackPending(key, created);
    m_cache.insert(key, new Render(memo), cost);
    return memo;
}

const VisualView::Render *VisualView::rendered(const Row &r)
{
    const int index = spanForRow(r);
    const auto &spans = m_model->spans();
    if (index < 0 || index >= int(spans.size()))
        return nullptr;
    const MarkdownModel::Span &span = spans[index];
    // An edited block shows its last parse until the reparse, unless it was
    // edited in rendered text (see rebuildRows).
    const int blockIndex = span.block >= 0 ? span.block : span.previous;
    const ItemRow *item = itemOfRow(rowOfLine(r.firstLine));
    const RowInfo &info = m_rows[rowOfLine(r.firstLine)];
    const bool chip = info.chip;
    const int joinedLines = info.joined ? r.lastLine - r.firstLine + 1 : 0;
    // The parsed blocks of a joined row.
    const int blocksHere = info.lastSpan > index && info.lastSpan < int(spans.size()) ? info.lastSpan - index + 1 : 1;
    int liveFirst = -1;
    int liveLast = -2;
    // (A chip is made from the block as it was parsed, edited or not.)
    const bool live = !item && !chip && span.block < 0 && liveLines(&liveFirst, &liveLast) && span.first <= liveLast
                      && span.last >= liveFirst && !m_partSpans.contains(index);
    if (blockIndex < 0 && !live && !item)
        return nullptr;

    const qreal width = textWidth();
    const qreal dpr = devicePixelRatioF();
    if (m_blockKeysGeneration != m_model->parseGeneration()) {
        m_blockRenderKeys.clear();
        m_blockKeysGeneration = m_model->parseGeneration();
    }
    const bool otherContext = m_rendersDpr != dpr || m_rendersOverflow != readActive() || m_rendersJustify != justifyMode();
    if (m_rendersRevision != m_model->revision() || otherContext) {
        if (otherContext)
            m_blockRenderKeys.clear();
        resetRenders();
        m_rendersRevision = m_model->revision();
        m_rendersWidth = width;
        m_rendersDpr = dpr;
        m_rendersOverflow = readActive();
        m_rendersJustify = justifyMode();
        m_rendersFont = bodyFont();
        m_rendersCodeFont = font();
        m_fontChanged = false;
    } else if (m_rendersWidth != width || m_fontChanged) {
        // Lazy reflow: keep m_renders at their old widths/fonts and reflow
        // only blocks when they are actually needed on screen.
        m_renderKeys.clear();
        m_blockRenderKeys.clear();
        m_rendersWidth = width;
        m_rendersFont = bodyFont();
        m_rendersCodeFont = font();
        m_fontChanged = false;
    }
    if (m_rendersFigureHeight != figureBoxHeight() || m_rendersFigureRevision != m_figureRevision) {
        dropFigureRenders();
        m_blockRenderKeys.clear();
        m_rendersFigureHeight = figureBoxHeight();
        m_rendersFigureRevision = m_figureRevision;
    }
    const qreal indent = sectionIndent(rowOfLine(r.firstLine));
    // (Pictures joined to those after them, or no longer: made again.)
    if (const auto it = m_renders.find(r.firstLine); it != m_renders.end() && it->second.joinedLines != joinedLines) {
        m_renderKiB -= it->second.cost;
        m_renders.erase(it);
        std::erase(m_renderOrder, r.firstLine);
    }
    if (const auto it = m_renders.find(r.firstLine); it != m_renders.end()) {
        Render &memo = it->second;
        const bool sameLayout = memo.block->indent() == indent && (memo.laidWidth < 0 || memo.laidWidth == width)
                                && (memo.laidFont.pointSizeF() <= 0 || memo.laidFont == bodyFont())
                                && (memo.laidCodeFont.pointSizeF() <= 0 || memo.laidCodeFont == font());
        if (sameLayout) {
            memo.used = m_frame;
            if (m_inPaint && memo.block->hasPendingMath())
                math::prioritize(memo.block->pendingMathKeys());
            return &memo;
        }
        RenderContext ctx = renderContext();
        ctx.indent = indent;
        RenderContext before = ctx;
        before.width = memo.laidWidth;
        before.font = memo.laidFont;
        before.codeFont = memo.laidCodeFont;
        before.figureWidth = qMin(before.width, figureColumns * QFontMetricsF(before.font).averageCharWidth());
        const QString oldBase = renderKey(before, memo.kind, memo.source);
        bool kept = memo.key.startsWith(oldBase);
        if (kept) {
            const QString key = renderKey(ctx, memo.kind, memo.source) + QStringView(memo.key).mid(oldBase.size());
            if (const Render *made = m_cache.object(key); made && made->source == memo.source && made->html == memo.html) {
                const quint64 used = memo.used;
                m_renderKiB += made->cost - memo.cost;
                memo = *made;
                memo.used = used;
                memo.joinedLines = joinedLines;
            } else if (memo.block->reflow(ctx)) {
                ++m_reflowCount;
                if (const Render *old = m_cache.object(memo.key); old && old->block == memo.block)
                    m_cache.remove(memo.key);
                memo.key = key;
                memo.laidWidth = ctx.width;
                memo.laidFont = ctx.font;
                memo.laidCodeFont = ctx.codeFont;
                // Rows of the same source share the block just laid out
                // again: what they note of its layout must follow, or one
                // of them would later take it for laid out as it noted.
                for (auto &[line, other] : m_renders) {
                    if (&other != &memo && other.block == memo.block) {
                        other.key = key;
                        other.laidWidth = ctx.width;
                        other.laidFont = ctx.font;
                        other.laidCodeFont = ctx.codeFont;
                    }
                }
                m_cache.insert(key, new Render(memo), memo.cost);
                if (memo.block->isPending())
                    trackPending(key, memo.block);
            } else {
                kept = false;
            }
        }
        if (kept) {
            memo.used = m_frame;
            if (m_inPaint && memo.block->hasPendingMath())
                math::prioritize(memo.block->pendingMathKeys());
            return &memo;
        }
        // The render made in its place joins the order again below: an entry
        // left here would name it twice, and the passes that drop renders
        // by walking the order would then meet one already gone.
        m_renderKiB -= memo.cost;
        m_renders.erase(it);
        std::erase(m_renderOrder, r.firstLine);
    }

    // The summary of a foldable section has an arrow, and what is in one is
    // moved in.
    const bool summary = isSummaryRow(rowOfLine(r.firstLine));
    std::optional<RenderContext> own;
    if (summary || indent > 0) {
        own = renderContext();
        own->indent = indent;
        if (summary)
            own->arrow = m_rows[rowOfLine(r.firstLine)].closed ? RenderContext::Arrow::Closed : RenderContext::Arrow::Open;
    }
    const RenderContext &ctx = own ? *own : renderContext();
    Render memo;
    if (item) {
        const int listBlock = m_itemLists[item->list].block;
        if (item->parsed >= 0) {
            // An item of the parse not edited since: the same whatever the
            // edits elsewhere (the cache's key would take reading its
            // source and HTML again at every keystroke).
            parsedItems(listBlock); // (A new parse clears the memo.)
            if (m_itemMemoKey != m_contextKey) {
                m_itemMemo.clear();
                m_itemMemoKey = m_contextKey;
            }
            const quint64 id = (quint64(quint32(listBlock)) << 32) | quint32(item->parsed);
            if (const auto it = m_itemMemo.find(id); it != m_itemMemo.end()) {
                memo = it->second;
            } else {
                memo = itemRender(*item, m_model->sourceText(r.firstLine, r.lastLine), ctx, figurePlace(r));
                if (m_itemMemo.size() >= size_t(renderMax / 2))
                    m_itemMemo.clear(); // (The cache keeps them.)
                m_itemMemo.emplace(id, memo);
            }
        } else {
            memo = itemRender(*item, m_model->sourceText(r.firstLine, r.lastLine), ctx, figurePlace(r));
        }
        if (memo.block->kind() == RenderedBlock::Kind::Rich && !memo.block->isRegularItem())
            irregularItem(listBlock);
    } else if (live) {
        const rust::Vec<core::Block> &blocks = liveBlocks(m_model->sourceText(span.first, span.last));
        const auto it = std::find_if(blocks.begin(), blocks.end(),
                                     [&](const core::Block &b) { return int(b.first_line) == r.firstLine - span.first; });
        if (it == blocks.end())
            return nullptr;
        std::optional<core::Block> joined;
        if (joinedLines > 0) {
            const auto after = std::find_if(it, blocks.end(), [&](const core::Block &b) {
                return int(b.first_line) > r.lastLine - span.first;
            });
            joined = joinedBlock({&*it, size_t(after - it)});
        }
        const core::Block &block = joined ? *joined : *it;
        memo = liveRender(block, m_model->sourceText(r.firstLine, summary ? qMin(r.lastLine, span.last) : r.lastLine),
                          r.firstLine, blockContext(ctx, block, r));
    } else {
    const bool joined = blocksHere > 1 && blockIndex + blocksHere <= m_model->parsedBlockCount();
    // A part of a long code box: the lines of the row, and where it sits in the box.
    const bool inParts = !chip && m_partSpans.contains(index);
    // Rendered before in this revision and context, and let go since (see
    // below): the cache may still have it, found without reading the
    // source (a block can be megabytes: a picture carried in the text).
    // Likewise, when a block is being edited in Source and awaiting reparse
    // (span.block < 0), keep showing its last render from this parse rather
    // than re-rendering the old parse against the new text on every key.
    const Render *known = nullptr;
    if (const auto it = m_renderKeys.find(r.firstLine);
        it != m_renderKeys.end() && span.block >= 0 && it->second.lastLine == r.lastLine
        && it->second.blockIndex == blockIndex && it->second.chip == chip && it->second.inParts == inParts)
        known = m_cache.object(it->second.key);
    else if (!chip && !inParts && !joined && m_blockKeysGeneration == m_model->parseGeneration()) {
        if (const auto bk = m_blockRenderKeys.find(blockIndex); bk != m_blockRenderKeys.end()) {
            if (const Render *cached = m_cache.object(bk->second);
                cached && (span.block < 0 || cached->source == m_model->sourceText(span.first, span.last)))
                known = cached;
        }
    }
    if (known && known->block->indent() == indent) {
        memo = *known;
    } else {
    // Paragraphs of pictures that stand together are one; the tags of a
    // foldable section show as its summary, and as nothing.
    std::optional<core::Block> made;
    const bool tags = summary || sections().ends.contains(blockIndex);
    if (joined)
        made = joinedBlock(m_model->parsedBlocks().subspan(blockIndex, blocksHere));
    else if (tags)
        made = folding::detailsBlock(m_model->parsedBlock(blockIndex), ctx.arrow == RenderContext::Arrow::Open);
    const core::Block &block = made ? *made : m_model->parsedBlock(blockIndex);
    RenderedBlock::Part part;
    QString source;
    if (inParts) {
        source = m_model->sourceText(r.firstLine, r.lastLine);
        part.first = r.firstLine == span.first;
        part.last = r.lastLine >= qMin(span.last, document()->blockCount() - 1);
        int wrap = -1;
        // (A stand-in's, edited since, as of the last parse: the whole text is
        // too much to read for each part at each key.)
        LongBox *box = blockIndex >= 0 ? &longBox(blockIndex) : nullptr;
        if (box)
            wrap = box->wrap;
        if (wrap == -1) {
            wrap = RenderedBlock::wrapsAnywhere(m_model->sourceText(span.first, span.last));
            if (box)
                box->wrap = wrap;
        }
        part.wrapAnywhere = wrap == 1;
        // Only the box's first part has the strip over it.
        part.strip = part.first && isCollapsible(blockClass(blockIndex).kind);
        if (part.last)
            part.error = RenderedBlock::partsError(block);
    } else {
        source = joined ? m_model->sourceText(r.firstLine, r.lastLine) : m_model->sourceText(span.first, span.last);
    }
    // Identical blocks render identically, so the source (by hash, checked
    // on a hit) is the key. A stand-in pairs an old parse with new source:
    // never mistake it for the real render of that source.
    const RenderContext &sized = chip || inParts ? ctx : blockContext(ctx, block, r);
    QString key = renderKey(sized, block.kind, source) + algorithmKey(block);
    if (chip)
        key += QStringLiteral("|chip");
    else if (inParts)
        key += QStringLiteral("|part:%1%2%3").arg(int(part.first)).arg(int(part.last)).arg(int(part.wrapAnywhere))
               + part.error;
    if (tags)
        key += QStringLiteral("|section:%1").arg(int(ctx.arrow));
    if (!inParts && span.block < 0)
        key += QStringLiteral("|stale:%1:%2").arg(m_model->parseGeneration()).arg(blockIndex);
    // A reference link is made from a definition elsewhere in the document:
    // the same source can then render differently, so what it was parsed
    // into is part of the key.
    if (!chip && !inParts && source.contains(u'['))
        key += QStringLiteral("|refs:%1").arg(qHashBits(block.html.data(), block.html.size()));
    const Render *hit = m_cache.object(key);
    if (hit && hit->source == source) {
        memo = *hit;
    } else {
        folding::Chip text;
        if (chip || (isCollapsible(blockClass(blockIndex).kind) && (!inParts || part.strip)))
            text = folding::chipText(block);
        if (joined && !text.label.isEmpty()) {
            if (const auto run = pictureRun(r))
                text.label = tr("%1 images").arg(run->count);
        }
        const std::shared_ptr<RenderedBlock> created(
            chip ? RenderedBlock::createChip({text.label, text.detail}, ctx)
                 : inParts ? RenderedBlock::createPart(source, part, ctx) : RenderedBlock::create(block, source, sized));
        const int cost = created->cost() + int(source.size() / 512);
        ++m_renderCount;
        memo = {source, key, created, block.kind, cost, isTextual(block, source)};
        memo.chipLabel = text.label;
        memo.chipDetail = text.detail;
        memo.laidWidth = ctx.width;
        memo.laidFont = ctx.font;
        memo.laidCodeFont = ctx.codeFont;
        if (created->isPending())
            trackPending(key, created);
        m_cache.insert(key, new Render(memo), cost);
    }
    if (span.block >= 0) {
        m_renderKeys[r.firstLine] = {key, r.lastLine, blockIndex, chip, inParts};
        if (!chip && !inParts && !joined)
            m_blockRenderKeys[blockIndex] = key;
    }
    }
    }
    if (memo.laidWidth < 0) {
        memo.laidWidth = ctx.width;
        memo.laidFont = ctx.font;
        memo.laidCodeFont = ctx.codeFont;
    }
    memo.used = m_frame;
    memo.joinedLines = joinedLines;
    if (m_inPaint && memo.block->hasPendingMath())
        math::prioritize(memo.block->pendingMathKeys());
    Render &kept = m_renders[r.firstLine] = std::move(memo);
    if (!m_figuresRendered && mayHaveFigure(kept.source))
        m_figuresRendered = true;
    if (m_figuresRendered && !std::exchange(m_showsPictures, true))
        ++picturedViews;
    // Keep the memos of the latest renders only: the cache holds the rest
    // within its budget, while memos on every block seen would keep them all
    // alive, however far the view has scrolled on. Those the paint in
    // progress asked for stay, though, or one block over the budget would be
    // made again for every other block shown with it.
    m_renderOrder.push_back(r.firstLine);
    m_renderKiB += kept.cost;
    for (size_t rotated = 0; rotated < m_renderOrder.size()
                             && (int(m_renders.size()) > renderMax || m_renderKiB > renderKiB);) {
        const int oldest = m_renderOrder.front();
        m_renderOrder.pop_front();
        const auto it = m_renders.find(oldest);
        if (it == m_renders.end())
            continue;
        if (oldest == r.firstLine || (it->second.used == m_frame && int(m_renders.size()) <= renderHardMax)) {
            m_renderOrder.push_back(oldest);
            ++rotated;
            continue;
        }
        m_renderKiB -= it->second.cost;
        m_renders.erase(it);
    }
    return &kept;
}

QString VisualView::renderKey(const RenderContext &ctx, core::BlockKind kind, const QString &source) const
{
    // Identical blocks render identically, so the source (by hash, checked
    // on a hit) is the key.
    QString key = QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10|%11|%12|%13")
                      .arg(int(ctx.width))
                      .arg(ctx.font.pointSizeF())
                      .arg(ctx.font.family())
                      .arg(ctx.lineHeight)
                      .arg(int(kind))
                      .arg(ctx.codeFont.family())
                      .arg(ctx.codeFont.pointSizeF())
                      .arg(ctx.devicePixelRatio)
                      .arg(source.size())
                      .arg(qHash(source))
                      .arg(ctx.overflow)
                      .arg(int(ctx.justify))
                      .arg(ctx.indent);
    // Only blocks with figures depend on the box they fit (the height of the
    // view) and on what the user made of them.
    if (mayHaveFigure(source)) {
        key += QStringLiteral("|fig:%1:%2:%3").arg(int(ctx.figureWidth)).arg(int(ctx.figureHeight)).arg(ctx.diagramTextFloor);
        QStringList ids = ctx.figureScales.keys();
        ids.sort();
        for (const QString &id : std::as_const(ids)) {
            key += QLatin1String("|size:") + id;
            const QMap<int, qreal> sizes = ctx.figureScales.value(id);
            for (auto it = sizes.cbegin(); it != sizes.cend(); ++it)
                key += QStringLiteral(":%1=%2").arg(it.key()).arg(it.value());
        }
        if (ctx.together)
            key += QStringLiteral("|together:%1:%2:%3").arg(int(ctx.together->how)).arg(ctx.together->size).arg(ctx.together->large);
    }
    return key;
}

bool VisualView::mayHaveFigure(const QString &source) const
{
    // (A diagram file's source does not say what it is.)
    return m_model->diagram() != folding::DiagramLanguage::None || RenderedBlock::mayHaveFigure(source);
}

bool VisualView::liveLines(int *first, int *last) const
{
    if (m_liveStart.isNull() || m_liveEnd.isNull())
        return false;
    *first = m_liveStart.blockNumber();
    *last = m_liveEnd.blockNumber();
    return true;
}

const rust::Vec<core::Block> &VisualView::liveBlocks(const QString &source)
{
    for (const LiveParse &parse : m_liveParses) {
        if (parse.source == source)
            return parse.blocks;
    }
    const QByteArray utf8 = source.toUtf8();
    m_liveParses.push_front({source, core::blocks(rust::Str(utf8.constData(), utf8.size()), m_model->parseOptions())});
    // A few: the block typed in, before and after the edit, and its rows.
    while (m_liveParses.size() > 4)
        m_liveParses.pop_back();
    return m_liveParses.front().blocks;
}

VisualView::Render VisualView::liveRender(const core::Block &parsed, const QString &source, int firstLine,
                                          const RenderContext &ctx)
{
    // Not the key of the document parse's render: a block parsed alone does
    // not see the link definitions and footnotes of the others.
    QString key = renderKey(ctx, parsed.kind, source) + algorithmKey(parsed) + QLatin1String("|live");
    // Task boxes name their line in the document.
    const std::string_view html(parsed.html.data(), parsed.html.size());
    const bool tasks = html.find("vn-task:") != std::string_view::npos;
    if (tasks)
        key += QStringLiteral("|at:%1").arg(firstLine);
    const bool arrow = ctx.arrow != RenderContext::Arrow::None && parsed.details != 0;
    if (arrow)
        key += QStringLiteral("|section:%1").arg(int(ctx.arrow));
    const Render *hit = m_cache.object(key);
    if (hit && hit->source == source)
        return *hit;
    core::Block block = arrow && parsed.details != 2 ? folding::detailsBlock(parsed, ctx.arrow == RenderContext::Arrow::Open) : parsed;
    if (tasks) {
        static const QRegularExpression task(QStringLiteral("vn-task:(\\d+)"));
        QString text = QString::fromUtf8(parsed.html.data(), qsizetype(parsed.html.size()));
        QString out;
        qsizetype at = 0;
        for (auto it = task.globalMatch(text); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            out += QStringView(text).mid(at, m.capturedStart(1) - at);
            out += QString::number(m.captured(1).toInt() + firstLine - int(parsed.first_line));
            at = m.capturedEnd(1);
        }
        out += QStringView(text).mid(at);
        const QByteArray utf8 = out.toUtf8();
        block.html = rust::String(utf8.constData(), utf8.size());
    }
    const std::shared_ptr<RenderedBlock> created(RenderedBlock::create(block, source, ctx));
    const int cost = created->cost() + int(source.size() / 512);
    ++m_renderCount;
    Render memo{source, key, created, parsed.kind, cost, isTextual(parsed, source)};
    if (created->stripHeight() > 0) {
        const folding::Chip text = folding::chipText(parsed);
        memo.chipLabel = text.label;
        memo.chipDetail = text.detail;
    }
    if (created->isPending())
        trackPending(key, created);
    m_cache.insert(key, new Render(memo), cost);
    return memo;
}

QString VisualView::renderedTextAt(int line)
{
    const Row r = row(rowOfLine(line));
    const RenderedBlock *block = r.rendered ? renderedForRow(r) : nullptr;
    return block ? block->renderedText() : QString();
}

std::vector<RenderedBlock::Figure> VisualView::figuresAtLine(int line)
{
    const Row r = row(rowOfLine(line));
    const RenderedBlock *block = r.rendered ? renderedForRow(r) : nullptr;
    return block ? block->figures() : std::vector<RenderedBlock::Figure>();
}

const RenderedBlock *VisualView::renderedForRow(const Row &r)
{
    const Render *render = rendered(r);
    return render ? render->block.get() : nullptr;
}

const VisualView::Render *VisualView::memoized(const Row &r) const
{
    if (m_rendersRevision != m_model->revision() || m_rendersDpr != devicePixelRatioF()
        || m_rendersOverflow != readActive() || m_rendersJustify != justifyMode() || m_rendersFigureHeight != figureBoxHeight()
        || m_rendersFigureRevision != m_figureRevision)
        return nullptr;
    const auto it = m_renders.find(r.firstLine);
    if (it == m_renders.end())
        return nullptr;
    const int index = rowOfLine(r.firstLine);
    const bool joined = index < int(m_rows.size()) && m_rows[index].joined;
    return it->second.joinedLines == (joined ? r.lastLine - r.firstLine + 1 : 0) ? &it->second : nullptr;
}

qreal VisualView::renderedRowHeight(const Row &r, qreal)
{
    // Rows kept from before the model changed (a hidden view's, measured
    // for its scroll bar as it is edited) are measured by their lines
    // alone, until they are made again when it is shown: their spans are
    // not the model's now, and nothing is rendered for a view not shown.
    if (!rowsMatchModel())
        return bodyLineHeight() * (r.lastLine - r.firstLine + 1);
    const int index = rowOfLine(r.firstLine);
    return ownRowHeight(r, index) + spaceUnderRow(index);
}

bool VisualView::rowsMatchModel() const
{
    return !m_rowsStale && m_rowsRevision == m_model->revision();
}

bool VisualView::isSpacerRow(int index) const
{
    if (index < 0 || index >= int(m_rows.size()))
        return false;
    const RowInfo &info = m_rows[index];
    if (!info.row.rendered)
        return false;
    if (info.span < 0)
        return true;
    const MarkdownModel::Span *span = spanOf(*m_model, info.span);
    if (info.chip || info.folded || !span)
        return false;
    const int block = span->block;
    return block >= 0 && block < m_model->parsedBlockCount()
           && (m_model->parsedBlock(block).kind == core::BlockKind::Hidden || isSectionEnd(index));
}

bool VisualView::sameBlock(int a, int b) const
{
    if (a < 0 || b < 0 || a >= int(m_rows.size()) || b >= int(m_rows.size()))
        return false;
    const int s = m_rows[a].span;
    const MarkdownModel::Span *span = spanOf(*m_model, m_rows[a].span);
    if (!span || m_rows[b].span != s)
        return false;
    // (Lines edited in rendered text show the blocks of their own parse,
    // each a row of the one span: those are blocks of their own.)
    return span->block >= 0 || m_partSpans.contains(s) || (itemOfRow(a) && itemOfRow(b));
}

// As in VS Code's preview, blank lines add no space of their own: between
// two blocks there is the space spacing::betweenBlocks sets, however many
// blank lines the source has there, none too. The first blank line after a
// block carries it (a click there lands on that line, which opens for
// typing); with none, the block's row carries it under its content. A blank
// line open for editing (the caret on it) shows as a line of source instead
// and takes the place of the space. Before the first block and after the
// last there is none.
qreal VisualView::spaceUnderRow(int index)
{
    const int count = int(m_rows.size());
    if (index < 0 || index >= count || !m_rows[index].row.rendered)
        return 0;
    const auto openBlank = [&](int i) { return m_rows[i].span < 0 && !m_rows[i].row.rendered; };
    if (isSpacerRow(index)) {
        if (index == 0 || isSpacerRow(index - 1) || openBlank(index - 1))
            return 0;
        int next = nextRowWithHeight(index + 1);
        while (next < count && isSpacerRow(next))
            ++next;
        if (next >= count || openBlank(next))
            return 0;
        return spacing::betweenBlocks(bodyLineHeight());
    }
    const int next = index + 1;
    if (next >= count || isSpacerRow(next) || openBlank(next) || sameBlock(index, next))
        return 0;
    return spacing::betweenBlocks(bodyLineHeight());
}

// A blank line after another: a gap row has no content, and spaceUnderRow
// gives it no space. (One after a block that renders as nothing takes no
// room either; it is left out, which costs a walk over that one row.)
bool VisualView::isFlatRow(int index) const
{
    const auto gap = [this](int i) { return m_rows[i].span < 0 && m_rows[i].row.rendered; };
    return index > 0 && index < int(m_rows.size()) && gap(index) && gap(index - 1);
}

std::pair<int, int> VisualView::flatRun(int index)
{
    const std::pair<int, size_t> version(m_readRevision, m_rows.size());
    if (m_flatRunsOf != version) {
        m_flatRuns.clear();
        m_flatRunsOf = version;
    }
    auto it = m_flatRuns.upper_bound(index);
    if (it != m_flatRuns.begin() && std::prev(it)->second > index)
        return *std::prev(it);
    // Walked once; later asks for any row of it are a lookup.
    int first = index;
    while (isFlatRow(first - 1))
        --first;
    int end = index + 1;
    while (isFlatRow(end))
        ++end;
    m_flatRuns.emplace(first, end);
    return {first, end};
}

int VisualView::nextRowWithHeight(int index)
{
    return isFlatRow(index) ? flatRun(index).second : index;
}

int VisualView::previousRowWithHeight(int index)
{
    return isFlatRow(index) ? flatRun(index).first - 1 : index;
}

qreal VisualView::ownRowHeight(const Row &r, const int index)
{
    if (spanForRow(r) < 0)
        return 0;
    // Before the first paint the width may change yet (a splitter lays out
    // a view it shows after showing it, and a mode switch shows it in a
    // half first): blocks not rendered at this width are measured roughly,
    // and rendered at the width the paint finds (see paintEvent).
    const int next = itemOfRow(index) ? neighbourItem(index, 1) : -1;
    // (Read mode lays a screen out before painting it: real heights.)
    if (m_unpainted && !readActive()) {
        const Render *render = memoized(r);
        const Render *after = next >= 0 ? memoized(m_rows[next].row) : nullptr;
        if (render && (!itemOfRow(index) || next < 0 || after))
            return render->block->itemAdvance(after ? after->block.get() : nullptr);
        m_estimated = true;
        // (A chip stands for a whole block, a folded heading for its section.)
        const RowInfo &info = m_rows[index];
        if (info.chip)
            return bodyLineHeight() * 2;
        if (info.folded) {
            const MarkdownModel::Span *span = spanOf(*m_model, info.span);
            return bodyLineHeight() * (span ? span->last - span->first + 1 : r.lastLine - r.firstLine + 1);
        }
        return bodyLineHeight() * (r.lastLine - r.firstLine + 1);
    }
    if (!m_inPaint) {
        if (const Render *memo = memoized(r)) {
            const qreal newW = textWidth();
            const bool stale = (memo->laidWidth > 0 && memo->laidWidth != newW) || m_fontChanged
                               || (memo->laidFont.pointSizeF() > 0 && memo->laidFont != bodyFont())
                               || (memo->laidCodeFont.pointSizeF() > 0 && memo->laidCodeFont != font());
            if (stale) {
                const qreal oldW = memo->laidWidth;
                const qreal wScale = (memo->block->kind() == RenderedBlock::Kind::Image)
                                         ? (oldW > 0 && newW > 0 && newW < oldW ? newW / oldW : 1.0)
                                         : (oldW > 0 && newW > 0 ? oldW / newW : 1.0);
                const qreal oldF = memo->laidFont.pointSizeF();
                const qreal newF = bodyFont().pointSizeF();
                const qreal fScale = (oldF > 0 && newF > 0) ? (newF / oldF) : 1.0;
                return qMax(bodyLineHeight(), memo->block->height() * wScale * fScale * fScale);
            }
        }
    }
    const Render *render = rendered(r);
    if (!render)
        return bodyLineHeight();
    // A list item reaches down to the next one (whose margin counts).
    const std::shared_ptr<RenderedBlock> block = render->block;
    std::shared_ptr<RenderedBlock> after;
    if (next >= 0) {
        if (const Render *nextRender = rendered(m_rows[next].row))
            after = nextRender->block;
    }
    return block->itemAdvance(after.get());
}

void VisualView::paintRenderedRow(QPainter &painter, const Row &r, const QRectF &rect)
{
    const Render *render = rendered(r);
    if (!render)
        return;
    const RenderedBlock *block = render->block.get();
    RenderedSelection selection = selectionForRow(r, block, render->source);
    const int rowIndex = rowOfLine(r.firstLine);
    const RowInfo *info = rowIndex < int(m_rows.size()) ? &m_rows[rowIndex] : nullptr;
    if (block->kind() == RenderedBlock::Kind::Chip) {
        selection.hot = m_hoverFold && r.firstLine == m_hoverLine;
        // A caret on the chip (at the start of its first line, see rebuildRows).
        const int start = document()->findBlockByNumber(r.firstLine).position();
        const QList<CaretRange> carets = caretRanges();
        selection.caretOn = hasFocus() && std::any_of(carets.cbegin(), carets.cend(),
                                                      [start](const CaretRange &c) { return c.position == start; });
    }
    // A wide block is slid sideways, cut at the column's edges (read mode
    // does that around this); its strip stays.
    const bool slides = !readActive() && block->contentWidth() > rect.width();
    const qreal slide = slides ? wideOffset(rowIndex) : m_wideSlide;
    const QPointF origin = rect.topLeft() - QPointF(slide, 0);
    if (slides) {
        painter.save();
        painter.setClipRect(rect, Qt::IntersectClip);
    }
    block->paint(painter, origin, rect.width(), selection);
    m_awaitsPictures = m_awaitsPictures || block->awaitsPictures();
    if (slides) {
        painter.restore();
        RenderedBlock::paintScrollBar(painter, block->scrollTrack(rect.width()).translated(rect.topLeft()),
                                      block->contentWidth(), slide,
                                      m_wideBarDrag.active && m_wideBarDrag.line == r.firstLine);
    }
    if (info && block->kind() != RenderedBlock::Kind::Chip) {
        // The pointer is over a block with a strip, or a heading.
        // (Read mode draws it over the column after its rows.)
        if (block->stripHeight() > 0 && r.firstLine == m_hoverLine && !readActive())
            paintStrip(painter, block, render, stripRect(rowIndex, rect.topLeft(), block));
        const MarkdownModel::Span *span = spanOf(*m_model, info->span);
        if (span && (info->folded || r.firstLine == m_hoverLine)) {
            if (blockClass(span->block >= 0 ? span->block : span->previous).kind == FoldKind::Heading)
                paintHeadingMarks(painter, *info, block, rect);
        }
    }
    if (block->kind() == RenderedBlock::Kind::Chip)
        return;
    if (const ItemRow *item = itemOfRow(rowOfLine(r.firstLine))) {
        const ItemList &list = m_itemLists[item->list];
        if (list.markers)
            block->paintItemMarker(painter, rect.topLeft(), list.ordered, list.start + item->index, selection.markerSelected);
    }
    // Carets in rendered text (editable views): where their source position
    // renders.
    if (m_paintCarets.empty())
        return;
    QTextDocument *doc = document();
    const int start = doc->findBlockByNumber(r.firstLine).position();
    const QTextBlock last = doc->findBlockByNumber(r.lastLine);
    const int end = last.position() + last.length() - 1;
    auto it = std::lower_bound(m_paintCarets.begin(), m_paintCarets.end(), start);
    for (; it != m_paintCarets.end() && *it <= end; ++it) {
        const QRectF caret = renderedCaretRect(*render, *it - start);
        // (In columns: only in the one that shows its line.)
        if (caret.center().y() >= m_paintPart.first && caret.center().y() < m_paintPart.second)
            painter.fillRect(caret.translated(origin), theme::color(theme::Role::text));
    }
}

QRectF VisualView::renderedCaretRect(const Render &render, int offset) const
{
    const RenderedBlock *block = render.block.get();
    if (block->kind() == RenderedBlock::Kind::Rich)
        offset = renderedOffsetFor(block->renderedText(), render.source, offset);
    if (const auto at = block->caretRect(offset))
        return *at;
    return QRectF(0, 0, 2, qMin<qreal>(bodyLineHeight(), block->height()));
}

void VisualView::paintEvent(QPaintEvent *event)
{
    if (m_unpainted) {
        // The rough heights give way to the real ones, at the same place:
        // the same source line at the top, and the caret in view if it was.
        std::optional<Place> estimatedPlace;
        if (m_estimated)
            estimatedPlace = place();
        m_unpainted = false;
        m_estimated = false;
        if (estimatedPlace) {
            relayout();
            restorePlace(*estimatedPlace);
            keepFollowing();
        }
    }
    ++m_frame;
    m_inPaint = true;
    m_paintedStrip = {};
    const auto endPaint = qScopeGuard([this] { m_inPaint = false; });
    // The carets drawn in rendered text (TextView draws those in source rows).
    m_paintCarets.clear();
    if (hasFocus() && caretBlinkOn() && !isReadOnly()) {
        for (const CaretRange &c : caretRanges())
            m_paintCarets.push_back(c.position);
        std::sort(m_paintCarets.begin(), m_paintCarets.end());
    }
    if (readActive()) {
        followIfDue();
        paintRead(event);
    } else
        TextView::paintEvent(event);
    m_paintCarets.clear();
    paintTableOverlay(event);
    paintPeekMark();
}

RenderedSelection VisualView::selectionForRow(const Row &r, const RenderedBlock *block, const QString &source) const
{
    RenderedSelection result;
    if (!block || block->kind() == RenderedBlock::Kind::Empty || spanForRow(r) < 0 || !hasSelection())
        return result;
    QTextDocument *doc = document();
    const QTextBlock first = doc->findBlockByNumber(r.firstLine);
    const QTextBlock last = doc->findBlockByNumber(r.lastLine);
    const int rowStart = first.position();
    const int rowEnd = last.position() + last.length() - 1; // Without the line break.

    QString text;
    for (const CaretRange &c : caretRanges()) {
        if (!c.hasSelection())
            continue;
        const int a = c.start();
        const int b = c.end();
        if (b <= rowStart || a >= rowEnd)
            continue;
        switch (block->kind()) {
        case RenderedBlock::Kind::Image: {
            // Highlight the picture when the selection spans its content.
            const int contentStart = r.lastLine > r.firstLine ? first.next().position() : rowStart;
            const int contentEnd = r.lastLine > r.firstLine ? last.position() : rowEnd;
            if (a <= contentStart && b >= contentEnd)
                result.whole = true;
            break;
        }
        case RenderedBlock::Kind::Code:
            // The code box is a plain-text copy of the source (a part of one
            // has the line break after it too).
            result.ranges.append({qMax(a, rowStart) - rowStart, qMin(b, rowEnd + 1) - rowStart});
            break;
        case RenderedBlock::Kind::Rich: {
            // Only a selection end inside the block needs the (linear) mapping.
            if (text.isNull())
                text = block->renderedText();
            const int from = a <= rowStart ? 0 : renderedOffsetFor(text, source, a - rowStart);
            const int to = b >= rowEnd ? int(text.size()) : renderedOffsetFor(text, source, b - rowStart);
            if (to > from)
                result.ranges.append({from, to});
            result.label = result.label || a - rowStart < noteLead(text, source);
            const int index = rowOfLine(r.firstLine);
            if (!itemOfRow(index))
                break;
            // An item of a long list: what the whole list would show of the
            // line break between items (see RenderedSelection).
            const int next = neighbourItem(index, 1);
            if (next >= 0 && b > rowStart) {
                const int breakAt = rowStart + itemBreak(text, source);
                if (a <= breakAt && b > breakAt)
                    result.runsOn = true;
            }
            const int previous = neighbourItem(index, -1);
            if (previous >= 0 && a < rowStart && to >= 1) {
                // From before the previous item's line break.
                const Row before = m_rows[previous].row;
                const Render *render = memoized(before);
                const int start = doc->findBlockByNumber(before.firstLine).position();
                result.markerSelected
                    = !render || a <= start + itemBreak(render->block->renderedText(), render->source);
            }
            break;
        }
        case RenderedBlock::Kind::Empty:
        case RenderedBlock::Kind::Chip:
            break;
        }
    }
    return result;
}

QTextCursor VisualView::lineUnitAt(int position) const
{
    // A rendered block is one paragraph however many source lines it has
    // (and rows it is made in).
    const QTextBlock b = document()->findBlock(position);
    const int index = rowOfLine(b.blockNumber());
    Row r = row(index);
    if (r.rendered && index < int(m_rows.size())
        && (m_partSpans.contains(m_rows[index].span) || m_itemSpans.contains(m_rows[index].span))) {
        int first = index;
        int last = index;
        while (first > 0 && m_rows[first - 1].span == m_rows[index].span)
            --first;
        while (last + 1 < int(m_rows.size()) && m_rows[last + 1].span == m_rows[index].span)
            ++last;
        r = {m_rows[first].row.firstLine, m_rows[last].row.lastLine, true};
    }
    if (!r.rendered || r.lastLine <= r.firstLine)
        return TextView::lineUnitAt(position);
    const QTextBlock last = document()->findBlockByNumber(r.lastLine);
    QTextCursor cursor(document());
    cursor.setPosition(document()->findBlockByNumber(r.firstLine).position());
    cursor.setPosition(last.next().isValid() ? last.next().position() : last.position() + last.length() - 1,
                       QTextCursor::KeepAnchor);
    return cursor;
}

void VisualView::mouseReleaseEvent(QMouseEvent *event)
{
    // (In read mode the caret the pointer places is on screen: no page turns to it.)
    const QScopedValueRollback<bool> pointing(m_readPointing, m_readPointing || readActive());
    if (m_wideBarDrag.active && event->button() == Qt::LeftButton) {
        m_wideBarDrag = {};
        viewport()->update();
        event->accept();
        return;
    }
    if (m_tableDrag.active && event->button() == Qt::LeftButton) {
        // The selection of cells, rows or columns is made as it was dragged.
        m_tableDrag = {};
        return;
    }
    const bool wasSelecting = isMouseSelecting();
    const PendingCell pending = std::exchange(m_pendingCell, PendingCell());
    TextView::mouseReleaseEvent(event);
    if (pending.active && event->button() == Qt::LeftButton && !isReadOnly()
        && (event->position().toPoint() - pending.pos).manhattanLength() <= QApplication::startDragDistance()) {
        // A click on a cell of a rendered table: its box, not the table's
        // source.
        if (openCellEditor(pending.line, pending.row, pending.col))
            return;
        // No box for this table: the click is a click on its text.
        const int index = rowOfLine(pending.line);
        if (index >= 0 && index < rowCount() && row(index).rendered) {
            QTextCursor cursor(document());
            cursor.setPosition(hitTestRenderedRow(row(index), pending.point));
            setTextCursor(cursor);
        }
    }
    realignLeftTable();
    // Editable: the blocks the selection touches open for editing now.
    if (wasSelecting && !isReadOnly())
        relayout();
}

void VisualView::paintLineBackground(QPainter &painter, int line, const QRectF &rect)
{
    // Source lines of the block being edited get the active-block shade and
    // a navy bar, as in the mockup.
    if (!m_highlightActiveBlock)
        return;
    const int index = rowOfLine(line);
    const int s = index < int(m_rows.size()) ? m_rows[index].span : -1;
    if (s < 0 || !m_expandedBlocks.contains(s))
        return;
    // (In columns `rect` is the column's.)
    const qreal left = (readActive() ? rect.left() : textLeft()) - activeBarInset;
    const qreal right = (readActive() ? rect.right() : viewport()->width() - sideMargin) + activeBarInset;
    const QRectF area(left, rect.top(), right - left, rect.height());
    painter.fillRect(area, theme::color(theme::Role::activeBlock));
    painter.fillRect(QRectF(left, rect.top(), 2, rect.height()), theme::color(theme::Role::accent));
}

int VisualView::hitTestRenderedRow(const Row &r, const QPointF &point)
{
    QTextDocument *doc = document();
    const QTextBlock first = doc->findBlockByNumber(r.firstLine);
    const int s = spanForRow(r);
    const Render *render = rendered(r);
    if (s < 0 || !render)
        return first.position();
    const RenderedBlock *block = render->block.get();
    // A chip is one unit: the start of its block.
    if (block->kind() == RenderedBlock::Kind::Chip)
        return first.position();

    switch (render->kind) {
    case core::BlockKind::Html: {
        const int pos = block->hitTest(point);
        if (pos < 0)
            return first.position();
        return first.position() + caretSourceOffset(block->renderedText(), render->source, pos);
    }
    case core::BlockKind::Code:
    case core::BlockKind::FrontMatter: {
        const int pos = block->hitTest(point);
        if (block->kind() == RenderedBlock::Kind::Code && pos >= 0)
            return qMin(first.position() + pos, doc->characterCount() - 1);
        [[fallthrough]];
    }
    default: {
        // Images (math, diagrams): the lower half is the end of the block, so
        // a drag past the picture selects all of it; else the first content line.
        if (block->kind() == RenderedBlock::Kind::Image && point.y() > block->height() / 2) {
            const QTextBlock last = doc->findBlockByNumber(r.lastLine);
            return last.position() + last.length() - 1;
        }
        const QTextBlock content = r.lastLine > r.firstLine ? first.next() : first;
        return content.position();
    }
    }
}

bool VisualView::renderedRowPressed(const Row &r, const QPointF &point, QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return false;
    const RenderedBlock *block = renderedForRow(r);
    if (!block)
        return false;
    const QString anchor = block->anchorAt(point);
    // A click on a wide table or equation that is not on text (where a click
    // would put the caret) shows all of it, as Open does.
    if (anchor.isEmpty() && readActive() && block->contentWidth() > textWidth() && !block->pictureDrawing() && zoomClick(event)
        && (block->kind() == RenderedBlock::Kind::Image || !block->textAt(point)) && openWideBlock(r))
        return true;
    if (anchor.isEmpty() && smallPicturePressed(r, block, point, event))
        return isReadOnly(); // (Editable, the caret goes to it too.)
    if (anchor.isEmpty())
        return openPicture(r, block, point, event) || tableCellPressed(r, point, event);
    if (anchor.startsWith(QLatin1String("vn-task:"))) {
        // A list item's boxes count from its first line.
        const int line = anchor.section(u':', 1).toInt();
        toggleTask(itemOfRow(rowOfLine(r.firstLine)) ? r.firstLine + line : line);
        return true;
    }
    Q_EMIT linkActivated(anchor);
    return true;
}

bool VisualView::zoomClick(const QMouseEvent *event) const
{
    // Read-only, a click is free to enlarge; editable, a click opens the
    // block's source, so it takes the link modifier (as for links in source).
    const auto mods = event->modifiers() & ~Qt::KeypadModifier;
    return isReadOnly() ? mods == Qt::NoModifier : mods == linkModifier();
}

bool VisualView::openPicture(const Row &r, const RenderedBlock *block, const QPointF &point,
                             const QMouseEvent *event)
{
    if (!zoomClick(event))
        return false;
    const auto picture = block->pictureAt(point);
    if (!picture)
        return false;
    if (block->isPictureGroup())
        return openGroup(r, block->groupPictureAt(point));
    QApplication::setOverrideCursor(Qt::WaitCursor);
    // A diagram or a formula is drawn as shapes, sharp at any zoom (one still
    // being drawn: as the picture that stands in for it).
    const auto formula = block->formula(-1);
    const ImageViewer::Entry entry =
        formula && !formula->shapes->pending
                ? formulaEntry(*formula)
                : ImageViewer::Entry{block->pictureImage(*picture), picture->title, drawInto(block->pictureDrawing()),
                                     block->pictureDrawingSize(), RenderedBlock::pictureVersion(*picture)};
    QApplication::restoreOverrideCursor();
    if (entry.image.isNull())
        return false;
    ItemRequest request;
    request.kind = block->kind() != RenderedBlock::Kind::Image ? ItemRequest::Kind::Figure
                   : block->pictureDrawing()                  ? ItemRequest::Kind::Diagram
                                                              : ItemRequest::Kind::Equation;
    const int index = spanForRow(r);
    const auto &spans = m_model->spans();
    const bool spanned = index >= 0 && index < int(spans.size());
    request.firstLine = spanned ? spans[index].first : r.firstLine;
    request.lastLine = spanned ? spans[index].last : r.lastLine;
    request.picture = picture->path.isEmpty() ? picture->url : picture->path;
    request.make = [entry](QWidget *parent) -> QDialog * {
        return new ImageViewer(std::vector<ImageViewer::Entry>{entry}, 0, parent);
    };
    request.refresh = [self = QPointer<VisualView>(this), kind = request.kind](QDialog *viewer, const QString &key,
                                                                              int first, int last) {
        return self ? self->refreshItem(viewer, kind, key, false, first, last) : ItemRefresh();
    };
    showItem(request);
    return true;
}

std::vector<TextView::LineAnchor> VisualView::rowLineAnchors(const Row &r, qreal height)
{
    // Gap and source rows are one line each; rendered blocks know where
    // their table rows, list items and code lines are.
    std::vector<LineAnchor> anchors;
    if (!r.rendered)
        return anchors;
    // (Rough heights spread the lines evenly; see renderedRowHeight.)
    if (r.lastLine != r.firstLine && !(m_unpainted && !readActive() && !memoized(r))) {
        if (const RenderedBlock *block = renderedForRow(r)) {
            for (const auto &[offset, y] : block->lineAnchors())
                anchors.push_back({qreal(r.firstLine + offset), y});
        }
    }
    // The space under a block's content is past its last line.
    if (spanForRow(r) >= 0) {
        if (const qreal space = spaceUnderRow(rowOfLine(r.firstLine)); space > 0)
            anchors.push_back({qreal(r.lastLine + 1), height - space});
    }
    return anchors;
}

void VisualView::toggleTask(int line)
{
    if (isReadOnly())
        return;
    const QTextBlock block = document()->findBlockByNumber(line);
    const QString text = block.text();
    static const QRegularExpression box(QStringLiteral("^\\s*(?:[-*+]|\\d+[.)])\\s+\\[([ xX])\\]"));
    const QRegularExpressionMatch m = box.match(text);
    if (!m.hasMatch())
        return;
    QTextCursor c(block);
    c.setPosition(block.position() + m.capturedStart(1));
    c.setPosition(block.position() + m.capturedEnd(1), QTextCursor::KeepAnchor);
    c.insertText(m.captured(1) == QLatin1String(" ") ? QStringLiteral("x") : QStringLiteral(" "));
    // A click is one edit, not typing: show the new state now.
    m_model->flush();
}

void VisualView::mouseMoveEvent(QMouseEvent *event)
{
    // (In read mode the caret the pointer places is on screen: no page turns to it.)
    const QScopedValueRollback<bool> pointing(m_readPointing, m_readPointing || readActive());
    if (m_wideBarDrag.active && wideBarMoved(event))
        return;
    if (m_tableDrag.active) {
        if (event->buttons() & Qt::LeftButton) {
            updateTableDrag(event->position());
            return;
        }
        m_tableDrag = {}; // (The release went elsewhere.)
    }
    if (m_pendingCell.active && (event->buttons() & Qt::LeftButton)
        && (event->position().toPoint() - m_pendingCell.pos).manhattanLength() > QApplication::startDragDistance()) {
        // A drag from a cell: the cells from it to the pointer are selected.
        const PendingCell pending = std::exchange(m_pendingCell, PendingCell());
        const int index = rowOfLine(pending.line);
        if (index >= 0 && index < rowCount() && row(index).rendered) {
            const Row r = row(index);
            const Render *render = memoized(r);
            if (render && render->block && render->block->tableGrid()) {
                const TableCheck &check = checkTable(r, render);
                TableSpot spot;
                spot.line = r.firstLine;
                spot.at = check.at;
                spot.rows = check.info.rows;
                spot.cols = check.info.cols;
                if (check.ok && !m_cellEditor) {
                    selectTableCells(SelectionMode::Cells, spot, pending.row, pending.col, false);
                    m_tableDrag.active = true;
                    updateTableDrag(event->position());
                    return;
                }
            }
        }
    }
    if (event->buttons() == Qt::NoButton) {
        const bool onReadChip = readChipHovered(event);
        updateHover(event->position().toPoint());
        updateFigureBar(event->position().toPoint());
        updateCodeBar(event->position().toPoint());
        updatePeek(event);
        // The edges of a table: arrows to select a column or a row, and the
        // marks to insert one.
        const TableSpot spot = tableSpotAt(event->position());
        setTableHover(spot);
        if (spot.zone != TableZone::None && spot.zone != TableZone::Cell) {
            if (spot.zone == TableZone::Column || spot.zone == TableZone::Row) {
                const bool down = spot.zone == TableZone::Column;
                const qreal ratio = viewport()->devicePixelRatioF();
                const int key = int(ratio * 100) * 2 + (down ? 1 : 0);
                auto cursor = m_edgeCursors.find(key);
                if (cursor == m_edgeCursors.end())
                    cursor = m_edgeCursors.insert(key, edgeArrowCursor(down, ratio));
                viewport()->setCursor(*cursor);
            } else {
                viewport()->setCursor(Qt::PointingHandCursor);
            }
            QToolTip::hideText();
            return;
        }
        if (m_hoverFold) {
            viewport()->setCursor(Qt::PointingHandCursor);
            QToolTip::hideText();
            return;
        }
        if (wideBarAt(event->position())) {
            viewport()->setCursor(Qt::ArrowCursor);
            QToolTip::hideText();
            return;
        }
        if (onReadChip) {
            viewport()->setCursor(Qt::PointingHandCursor);
            QToolTip::hideText();
            return;
        }
        // Pointing hand and URL tooltip over links in rendered text.
        QPointF origin;
        const int index = rowAtPoint(event->position(), &origin);
        QString anchor;
        bool zoomable = false;
        if (index >= 0 && row(index).rendered) {
            if (const RenderedBlock *block = renderedForRow(row(index))) {
                const QPointF point = event->position() - origin;
                anchor = block->anchorAt(point);
                bool small = false;
                block->groupPictureAt(point, &small);
                zoomable = anchor.isEmpty() && (small || (zoomClick(event) && block->pictureAt(point)));
            }
        }
        viewport()->setCursor(anchor.isEmpty() && !zoomable ? Qt::IBeamCursor : Qt::PointingHandCursor);
        if (!anchor.isEmpty() && !anchor.startsWith(QLatin1String("vn-task:")))
            QToolTip::showText(event->globalPosition().toPoint(), plainToolTip(anchor), viewport());
        else
            QToolTip::hideText();
    }
    TextView::mouseMoveEvent(event);
}

void VisualView::updateHover(const QPoint &point)
{
    int line = -1;
    bool onFold = false;
    if (viewport()->rect().contains(point)) {
        QPointF origin;
        // Over a block's strip (shown over the space above it), that block.
        const std::optional<StripHit> strip = stripAt(point);
        const int index = strip ? strip->index : rowAtPoint(point, &origin);
        if (index >= 0 && index < int(m_rows.size()) && m_rows[index].row.rendered && m_rows[index].span >= 0) {
            line = m_rows[index].row.firstLine;
            onFold = foldSpotAt(point).where != FoldSpot::None;
        }
    }
    if (line == m_hoverLine && onFold == m_hoverFold)
        return;
    m_hoverLine = line;
    m_hoverFold = onFold;
    viewport()->update();
}

bool VisualView::viewportEvent(QEvent *event)
{
    if (event->type() == QEvent::Leave) {
        if (!m_readPreviewTouch)
            clearReadChipPreview();
        updateHover(QPoint(-1, -1));
        clearTableHover();
        hidePeek();
        // (Not left when the pointer went on to the bar.)
        updateFigureBar(viewport()->mapFromGlobal(QCursor::pos()));
        updateCodeBar(viewport()->mapFromGlobal(QCursor::pos()));
    }
    return TextView::viewportEvent(event);
}

// ---------------------------------------------------------------------------
// Figures

qreal VisualView::figureBoxHeight() const
{
    // (In read mode: of a column.)
    const int shown = readActive() ? readLayout().height : viewport()->height();
    const int steps = int(shown * figureHeightPart) / figureHeightStep;
    return qMax(1, steps) * qreal(figureHeightStep);
}

// A diagram file's one diagram is kept as that, whatever its code is now.
static QString layoutFigureId(const MarkdownModel *model, const QString &id)
{
    return model->diagram() == folding::DiagramLanguage::None ? id : figures::documentDiagramId();
}

void VisualView::setReadingLayouts(ReadingLayouts *layouts)
{
    if (m_layouts == layouts)
        return;
    if (m_layouts) {
        disconnect(m_layouts, nullptr, this, nullptr);
        if (m_layouts->parent() == this)
            delete m_layouts;
    }
    m_layouts = layouts;
    m_figureScalesSerial = -1;
    connect(m_layouts, &ReadingLayouts::changed, this, &VisualView::figureScalesChanged);
    figureScalesChanged();
}

void VisualView::setLayoutName(const QString &name)
{
    if (m_layoutName == name)
        return;
    m_layoutName = name;
    figureScalesChanged();
}

LayoutView VisualView::layoutView() const
{
    if (!m_layoutName.isEmpty())
        return {0, m_layoutName};
    return {readActive() ? readLayout().count : 0, {}};
}

void VisualView::figureScalesChanged()
{
    // (A hidden view takes them when it is shown.)
    if (!isVisible())
        return;
    // Pictures shown together in another way: the top of the view stays.
    std::optional<Place> kept;
    if (groupsRegroup())
        kept = place();
    if (!takeFigureScales())
        return;
    hidePeek();
    if (!m_sizingFigure) // (Whose bar stays.)
        hideFigureBar();
    relayout();
    if (kept)
        restorePlace(*kept);
}

bool VisualView::takeFigureScales()
{
    const LayoutView view = layoutView();
    if (!m_layouts || (m_figureScalesSerial == m_layouts->serial() && m_figureScalesOf == view))
        return false;
    // (The serial after: it reads the folder the first time.)
    FigureScales scales = m_layouts->figureScales(view);
    GroupChoices choices = m_layouts->groupChoices(view);
    if (groupsRegroup())
        m_rowsStale = true;
    m_figureScalesSerial = m_layouts->serial();
    m_figureScalesOf = view;
    if (scales == m_figureScales && choices == m_groupChoices)
        return false;
    m_figureScales = std::move(scales);
    m_groupChoices = std::move(choices);
    ++m_figureRevision;
    return true;
}

FigureScales VisualView::figureScales()
{
    takeFigureScales();
    FigureScales scales = m_figureScales;
    if (m_model->diagram() != folding::DiagramLanguage::None && !scales.isEmpty()) {
        // (By its code, as everything that draws it knows it.)
        const QMap<int, qreal> own = scales.value(figures::documentDiagramId());
        scales.clear();
        for (const core::Block &block : m_model->parsedBlocks()) {
            for (const figures::Found &figure : figures::find(block))
                scales.insert(figure.id, own);
        }
    }
    return scales;
}

const FigureIndex &VisualView::figureIndex()
{
    if (m_figureIndexGeneration != m_model->parseGeneration()) {
        m_figureIndexGeneration = m_model->parseGeneration();
        m_figureIndex = FigureIndex(m_model->parsedBlocks());
    }
    return m_figureIndex;
}

FigureIndex::Place VisualView::figurePlace(const Row &r)
{
    if (const ItemRow *item = itemOfRow(rowOfLine(r.firstLine))) {
        const int block = m_itemLists[item->list].block;
        if (item->live < 0)
            return {block, item->from};
        // Edited since the parse: after the last item before it that was not.
        for (int i = int(item - m_itemRows.data()) - 1; i >= 0 && m_itemRows[i].list == item->list; --i) {
            if (m_itemRows[i].live < 0)
                return {block, m_itemRows[i].to};
        }
        return {block, 0};
    }
    return placeOfSpan(spanForRow(r));
}

FigureIndex::Place VisualView::placeOfSpan(int span) const
{
    const auto &spans = m_model->spans();
    for (int i = span; i >= 0 && i < int(spans.size()); --i) {
        const int block = spans[i].block >= 0 ? spans[i].block : spans[i].previous;
        if (block >= 0)
            return {i == span ? block : block + 1, 0};
    }
    return {};
}

const RenderContext &VisualView::contextWith(const RenderContext &ctx, const QList<figures::Found> &found,
                                             FigureIndex::Place place)
{
    FigureScales here;
    if (m_model->diagram() != folding::DiagramLanguage::None) {
        if (const auto own = m_figureScales.constFind(figures::documentDiagramId()); own != m_figureScales.cend() && !found.isEmpty())
            here.insert(found.first().id, *own);
    } else if (!found.isEmpty()) {
        here = figureIndex().scalesAt(m_figureScales, found, place);
    }
    if (here.isEmpty())
        return ctx;
    m_contextWithFigures = ctx;
    m_contextWithFigures.figureScales = std::move(here);
    return m_contextWithFigures;
}

bool VisualView::dropFigureRenders()
{
    bool dropped = false;
    std::erase_if(m_renderOrder, [&](int line) {
        const auto it = m_renders.find(line);
        if (it == m_renders.end() || !mayHaveFigure(it->second.source))
            return false;
        m_renderKiB -= it->second.cost;
        m_renders.erase(it);
        dropped = true;
        return true;
    });
    // (The items' memos are keyed by the context, which has changed.)
    m_renderKeys.clear();
    return dropped;
}

void VisualView::hideFigureBar()
{
    m_figureHover = {};
    if (m_figureBar)
        m_figureBar->hide();
}

void VisualView::updateFigureBar(const QPoint &point)
{
    // The pointer is on the bar: the figure under it is the one it is over.
    if (m_figureBar && m_figureBar->isVisible() && m_figureBar->geometry().contains(point))
        return;
    QPointF origin;
    const int index = rowAtPoint(point, &origin);
    if (index < 0 || !row(index).rendered)
        return hideFigureBar();
    const Row r = row(index);
    const Render *render = memoized(r);
    if (!render || !render->block)
        return hideFigureBar();
    const QPointF local = point - origin;
    for (const RenderedBlock::Figure &figure : render->block->figures()) {
        if (!figure.rect.contains(local) || figure.fittedWidth < minFigureBarWidth)
            continue;
        // (Which sizes a group can have takes laying it out at them: not at
        // every move of the pointer.)
        if (render->block->isPictureGroup() && m_figureBar && m_figureBar->isVisible() && m_figureHover.line == r.firstLine
            && m_figureHover.index == figure.index && m_figureHover.rect == figure.rect.translated(origin))
            return;
        return placeFigureBar(r.firstLine, figure, origin);
    }
    hideFigureBar();
}

void VisualView::placeFigureBar(int line, const RenderedBlock::Figure &figure, const QPointF &rowOrigin)
{
    if (!m_figureBar) {
        m_figureBar = new FigureBar(viewport());
        connect(m_figureBar, &FigureBar::action, this, [this](FigureBar::Action action) { figureAction(int(action)); });
        // Off the bar and not on the figure either: it goes.
        connect(m_figureBar, &FigureBar::pointerLeft, this,
                [this] { updateFigureBar(viewport()->mapFromGlobal(QCursor::pos())); });
    }
    m_figureHover = {line, figure.index, figure.rect.translated(rowOrigin)};
    const qreal eps = 1e-6;
    bool smaller = figure.factor > RenderedBlock::minFigureFactor + eps;
    bool larger = figure.factor < figure.maxFactor - eps;
    if (const Render *render = memoized(row(rowOfLine(line))); render && render->block->isPictureGroup()) {
        // The whole group is made smaller or larger, its rows with it.
        smaller = render->block->nextGroupSize(-1).has_value();
        larger = render->block->nextGroupSize(1).has_value();
    }
    m_figureBar->setFigure(int(figure.percent), smaller, larger, qAbs(figure.factor - 1) < eps);
    m_figureBar->adjustSize();
    const QSize size = m_figureBar->size();
    // At the figure's top right corner, within the view (a wide diagram's
    // is cut off at the column's right edge).
    const qreal columnRight = rowOrigin.x() + wideOffset(rowOfLine(line)) + textWidth();
    const int x = int(qMin(rowOrigin.x() + figure.rect.right(), columnRight)) - size.width() - figureBarInset;
    const int y = int(rowOrigin.y() + figure.rect.top()) + figureBarInset;
    m_figureBar->move(qBound(0, x, qMax(0, viewport()->width() - size.width())),
                      qBound(2, y, qMax(2, viewport()->height() - size.height() - 2)));
    m_figureBar->show();
    m_figureBar->raise();
}

void VisualView::figureAction(int action)
{
    if (m_figureHover.line < 0)
        return;
    const int line = m_figureHover.line;
    const int number = m_figureHover.index;
    const Row r = row(rowOfLine(line));
    const Render *render = memoized(r);
    if (!render || !render->block)
        return;
    const auto figures = render->block->figures();
    const auto found = std::find_if(figures.begin(), figures.end(),
                                    [&](const RenderedBlock::Figure &f) { return f.index == number; });
    if (found == figures.end())
        return;
    // Whole hundredths, so that − and + undo each other.
    const auto hundredths = [](qreal factor) { return qRound(factor * 100) / 100.0; };
    qreal factor = 1;
    if (action == int(FigureBar::Action::Smaller))
        factor = qMax(RenderedBlock::minFigureFactor, hundredths(found->factor - RenderedBlock::figureStep));
    else if (action == int(FigureBar::Action::Larger))
        factor = qMin(found->maxFactor, hundredths(found->factor + RenderedBlock::figureStep));
    const QScopedValueRollback<bool> sizing(m_sizingFigure, true);
    if (render->block->isPictureGroup()) {
        const std::optional<PictureRun> run = pictureRun(r);
        const std::optional<qreal> next = action == int(FigureBar::Action::Smaller)  ? render->block->nextGroupSize(-1)
                                          : action == int(FigureBar::Action::Larger) ? render->block->nextGroupSize(1)
                                                                                     : 1;
        if (!run || !next)
            return;
        GroupChoice choice = run->choice;
        choice.size = *next;
        setGroupChoice(*run, choice);
    } else {
        // Kept as the one of the document it is: that lays this view out
        // again, and the others showing the layout (figureScalesChanged).
        const int nth = figureIndex().before(found->id, figurePlace(r)) + found->nth;
        m_layouts->setFigureScale(layoutView(), layoutFigureId(m_model, found->id), nth, factor);
    }
    // The figure changed size; the bar follows its corner.
    const Row again = row(rowOfLine(line));
    const RenderedBlock *block = renderedForRow(again);
    const std::optional<QPointF> origin = block ? rowOrigin(line) : std::nullopt;
    if (!origin)
        return hideFigureBar();
    for (const RenderedBlock::Figure &figure : block->figures()) {
        if (figure.index == number)
            return placeFigureBar(line, figure, *origin);
    }
    hideFigureBar();
}

// ---------------------------------------------------------------------------
// Selecting cells, rows and columns; quick insert

VisualView::TableSpot VisualView::tableSpotAt(const QPointF &p)
{
    if (isReadOnly() || !markdownEditing())
        return {};
    // The band above a table reaches over the space above it, where its
    // strip is: the strip's chevron comes first there (a click on it
    // collapses the table); the rest of the strip is the band's.
    if (const std::optional<StripHit> strip = stripAt(p); strip && p.y() < strip->rowTop) {
        if (QRectF(strip->rect.left(), strip->rect.top(), 2 * stripLabelPad, strip->rect.height()).contains(p))
            return {};
    }
    // The row under the pointer, then the one that starts just below it (the
    // band above a table is in the space before it).
    const auto inRow = [&](int index, const QPointF &origin, const QPointF &at) -> TableSpot {
        if (index < 0)
            return {};
        const Row r = row(index);
        if (!r.rendered)
            return {};
        const Render *render = memoized(r);
        if (!render || !render->block)
            return {};
        const RenderedBlock::TableGrid *grid = render->block->tableGrid();
        if (!grid)
            return {};
        const TableCheck &check = checkTable(r, render);
        if (!check.ok)
            return {};
        TableSpot spot;
        spot.line = r.firstLine;
        spot.at = check.at;
        spot.rows = grid->rows();
        spot.cols = grid->cols();
        spot.origin = origin;
        spot.left = origin.x() + wideOffset(index);
        spot.right = spot.left + textWidth();
        spot.bottom = origin.y() + grid->ys.back();
        if (const ReadHit hit = readActive() ? readHitAt(at, true) : ReadHit(); hit.index >= 0) {
            const md::Segment &segment = m_readFlow->screen().columns[hit.column].segments[hit.index];
            const qreal header = segment.repeatHeader ? m_readRows->headerHeight(segment.row) : 0;
            // (The table's own bottom, if this part has it: without the space under it.)
            spot.bottom = hit.top + header + qMin<qreal>(segment.yTo, grid->ys.back()) - segment.yFrom;
        }
        spot.grid = grid;
        const qreal lx = p.x() - origin.x();
        const qreal ly = p.y() - origin.y();
        const qreal x0 = grid->xs.front();
        const qreal x1 = grid->xs.back();
        const qreal y0 = grid->ys.front();
        const qreal y1 = grid->ys.back();
        // The border nearest to a coordinate, no nearer the start than
        // `first`, and whether it is near enough (and its cells wide enough)
        // for the mark.
        const auto border = [](const std::vector<qreal> &edges, qreal v, int first, int *index) {
            const int count = int(edges.size());
            int k = int(std::lower_bound(edges.begin() + first, edges.end(), v) - edges.begin());
            if (k >= count || (k > first && v - edges[k - 1] < edges[k] - v))
                --k;
            *index = k;
            qreal room = insertReach;
            if (k > 0)
                room = qMin(room, (edges[k] - edges[k - 1]) / 3);
            if (k + 1 < count)
                room = qMin(room, (edges[k + 1] - edges[k]) / 3);
            return qAbs(v - edges[k]) <= room;
        };
        if (ly >= y0 - tableBandOut && ly < y0 + tableBandIn && lx >= x0 - insertReach && lx <= x1 + insertReach) {
            int k = 0;
            if (check.canInsert && border(grid->xs, lx, 0, &k)) {
                spot.zone = TableZone::InsertColumn;
                spot.index = k;
                return spot;
            }
            if (lx >= x0 && lx < x1) {
                spot.zone = TableZone::Column;
                spot.index = grid->colAt(lx);
                return spot;
            }
        }
        if (lx >= x0 - tableBandOut && lx < x0 + tableBandIn && ly >= y0 - insertReach && ly <= y1 + insertReach) {
            int k = 0;
            if (check.canInsert && border(grid->ys, ly, 1, &k)) {
                spot.zone = TableZone::InsertRow;
                spot.index = k;
                return spot;
            }
            if (ly >= y0 && ly < y1) {
                spot.zone = TableZone::Row;
                spot.index = grid->rowAt(ly);
                return spot;
            }
        }
        if (lx >= x0 && lx < x1 && ly >= y0 && ly < y1) {
            spot.zone = TableZone::Cell;
            spot.row = grid->rowAt(ly);
            spot.col = grid->colAt(lx);
        }
        return spot;
    };
    QPointF origin;
    const int index = rowAtPoint(p, &origin);
    TableSpot spot = inRow(index, origin, p);
    if (spot.zone != TableZone::None)
        return spot;
    const QPointF under = p + QPointF(0, tableBandOut);
    QPointF below;
    const int next = rowAtPoint(under, &below);
    if (next < 0 || (next == index && below == origin))
        return {};
    return inRow(next, below, under);
}

void VisualView::setTableHover(const TableSpot &spot)
{
    const bool insert = spot.zone == TableZone::InsertColumn || spot.zone == TableZone::InsertRow;
    if (!insert) {
        clearTableHover();
        return;
    }
    if (m_tableHover.zone == spot.zone && m_tableHover.line == spot.line && m_tableHover.index == spot.index
        && m_tableHover.origin == spot.origin)
        return;
    const QRect old = m_tableHover.area;
    const bool column = spot.zone == TableZone::InsertColumn;
    const RenderedBlock::TableGrid &g = *spot.grid;
    const qreal left = spot.origin.x();
    const qreal top = spot.origin.y();
    TableHover hover;
    hover.origin = spot.origin;
    hover.zone = spot.zone;
    hover.line = spot.line;
    hover.index = spot.index;
    if (column) {
        const qreal x = left + g.xs[spot.index];
        hover.center = QPointF(x, top + g.ys.front() - markOffset);
        hover.from = QPointF(x, top + g.ys.front() - markOffset);
        hover.to = QPointF(x, spot.bottom);
    } else {
        const qreal y = top + g.ys[spot.index];
        const qreal from = qMax(left + g.xs.front(), spot.left) - markOffset;
        hover.center = QPointF(from, y);
        hover.from = QPointF(from, y);
        hover.to = QPointF(qMin(left + g.xs.back(), spot.right), y);
    }
    hover.area = QRectF(hover.from, hover.to).normalized().adjusted(-markRadius - 2, -markRadius - 2, markRadius + 2, markRadius + 2).toAlignedRect();
    m_tableHover = hover;
    if (!old.isNull())
        viewport()->update(old);
    viewport()->update(hover.area);
}

void VisualView::clearTableHover()
{
    if (m_tableHover.zone == TableZone::None)
        return;
    const QRect area = m_tableHover.area;
    m_tableHover = {};
    viewport()->update(area);
}

void VisualView::mousePressEvent(QMouseEvent *event)
{
    // (In read mode the caret the pointer places is on screen: no page turns to it.)
    const QScopedValueRollback<bool> pointing(m_readPointing, m_readPointing || readActive());
    // The scrollbar under a wide table, equation or diagram.
    if (wideBarPressed(event)) {
        clearReadChipPreview();
        return;
    }
    if (readChipPressed(event))
        return;
    if (event->button() == Qt::LeftButton && !isReadOnly() && markdownEditing()) {
        TableSpot spot = tableSpotAt(event->position());
        const bool shift = (event->modifiers() & ~Qt::KeypadModifier) == Qt::ShiftModifier;
        const bool onBand = spot.zone != TableZone::None && spot.zone != TableZone::Cell;
        if (onBand && m_cellEditor) {
            // What was typed goes in first, and may change the table's widths.
            closeCellEditor(TableCellEditor::Exit::Commit);
            spot = tableSpotAt(event->position());
        }
        if (spot.zone != TableZone::None && spot.zone != TableZone::Cell) {
            setFocus(Qt::MouseFocusReason);
            event->accept();
            tablePressed(spot, event);
            return;
        }
        if (m_tableSel.active) {
            if (shift && spot.zone == TableZone::Cell && spot.line == m_tableSel.line && tableSelectionValid()) {
                // Shift+click on a cell grows the selection to it.
                setFocus(Qt::MouseFocusReason);
                event->accept();
                selectTableCells(m_tableSel.mode, spot, spot.row, spot.col, true);
                return;
            }
            clearTableSelection();
        }
    }
    // Chevrons, chips and strips collapse and open, in a locked view too.
    // (The band above a table, which reaches over its strip, comes first,
    // but for the strip's chevron: see tableSpotAt.)
    if (event->button() == Qt::LeftButton && foldPressed(event))
        return;
    typingMousePress(event);
}

void VisualView::mouseDoubleClickEvent(QMouseEvent *event)
{
    // (In read mode the caret the pointer places is on screen: no page turns to it.)
    const QScopedValueRollback<bool> pointing(m_readPointing, m_readPointing || readActive());
    if (readChipPressed(event))
        return;
    // The second click of a click on a fold is a click on it too: the first
    // changed what is under the pointer, and this one opens no source. But a
    // summary's text has no other way to be edited: it opens as source, the
    // section as it was before the first click.
    if (event->button() == Qt::LeftButton) {
        const FoldSpot spot = foldSpotAt(event->position());
        if (spot.where == FoldSpot::Summary && !isReadOnly())
            toggleSection(rowOfLine(spot.line));
        else if (spot.where != FoldSpot::None) {
            event->accept();
            return;
        }
    }
    // A quick second click on an edge is another click on it, not a word.
    if (event->button() == Qt::LeftButton && !isReadOnly() && markdownEditing()) {
        const TableSpot spot = tableSpotAt(event->position());
        if (spot.zone != TableZone::None && spot.zone != TableZone::Cell) {
            mousePressEvent(event);
            return;
        }
    }
    typingMouseDoubleClick(event);
}

void VisualView::tablePressed(const TableSpot &spot, QMouseEvent *event)
{
    const bool extend = (event->modifiers() & ~Qt::KeypadModifier) == Qt::ShiftModifier;
    switch (spot.zone) {
    case TableZone::InsertColumn:
    case TableZone::InsertRow:
        clearTableSelection();
        insertAtBorder(spot);
        break;
    case TableZone::Column:
        selectTableCells(SelectionMode::Columns, spot, 0, spot.index, extend);
        m_tableDrag.active = true;
        break;
    case TableZone::Row:
        selectTableCells(SelectionMode::Rows, spot, spot.index, 0, extend);
        m_tableDrag.active = true;
        break;
    default:
        break;
    }
}

void VisualView::insertAtBorder(const TableSpot &spot)
{
    clearTableHover();
    const int line = spot.line + spot.at;
    using Op = md::TableOp;
    bool done = false;
    if (spot.zone == TableZone::InsertRow)
        done = editTableAt(line, Op::RowBelow, spot.index - 1, 0, {}, false);
    else if (spot.index < spot.cols)
        done = editTableAt(line, Op::ColumnLeft, 0, spot.index, {}, false);
    else
        done = editTableAt(line, Op::ColumnRight, 0, spot.cols - 1, {}, false);
    if (done)
        m_model->flush(); // Show it now.
    scheduleToolbarUpdate();
}

void VisualView::selectTableCells(SelectionMode mode, const TableSpot &spot, int row, int col, bool extend)
{
    TableSelection s;
    if (extend && m_tableSel.active && m_tableSel.line == spot.line && m_tableSel.mode == mode) {
        s = m_tableSel;
    } else {
        s.active = true;
        s.mode = mode;
        s.line = spot.line;
        s.at = spot.at;
        s.rows = spot.rows;
        s.cols = spot.cols;
        s.anchorRow = row;
        s.anchorCol = col;
    }
    s.row = row;
    s.col = col;
    s.revision = document()->revision();
    setTableSelection(s);
}

void VisualView::updateTableDrag(const QPointF &p)
{
    if (!m_tableSel.active)
        return;
    const int index = rowOfLine(m_tableSel.line);
    if (index < 0 || index >= rowCount())
        return;
    const Row r = row(index);
    const Render *render = r.rendered ? memoized(r) : nullptr;
    const RenderedBlock::TableGrid *grid = render && render->block ? render->block->tableGrid() : nullptr;
    if (!grid)
        return;
    // (The table's edges clamp: a pointer past the table selects up to its end.)
    TableSelection s = m_tableSel;
    int col = 0;
    int row = 0;
    if (readActive()) {
        const ReadHit hit = readHitAt(p, false);
        const int at = hit.index >= 0 ? m_readFlow->screen().columns[hit.column].segments[hit.index].row : INT_MAX;
        const int column = readColumnOf(QRectF(p, QSizeF(0, 0)));
        const qreal left = readColumnRect(column).left() - wideOffset(index);
        col = grid->colAt(p.x() - left);
        if (at == index) {
            const md::Segment &segment = m_readFlow->screen().columns[hit.column].segments[hit.index];
            const qreal y = p.y() - readOrigin(hit).y();
            row = grid->rowAt(hit.header ? y : qBound<qreal>(segment.yFrom, y, segment.yTo - 1));
        } else {
            row = at > index ? s.rows - 1 : 0;
        }
    } else {
        qreal top = 0;
        qreal bottom = 0;
        if (!lineBounds(m_tableSel.line, &top, &bottom))
            return;
        col = grid->colAt(p.x() - textLeft());
        row = grid->rowAt(p.y() - top);
    }
    if (s.mode != SelectionMode::Rows)
        s.col = col;
    if (s.mode != SelectionMode::Columns)
        s.row = row;
    if (s == m_tableSel)
        return;
    setTableSelection(s);
}

bool VisualView::tableSelectionValid()
{
    if (!m_tableSel.active)
        return false;
    if (m_tableSel.revision != document()->revision()) {
        clearTableSelection();
        return false;
    }
    return true;
}

QList<QRectF> VisualView::selectionViewRects()
{
    const TableSelection &s = m_tableSel;
    if (!s.active)
        return {};
    const int index = rowOfLine(s.line);
    if (index < 0 || index >= rowCount())
        return {};
    const Row r = row(index);
    if (!r.rendered || r.firstLine != s.line)
        return {};
    const Render *render = memoized(r);
    const RenderedBlock::TableGrid *grid = render && render->block ? render->block->tableGrid() : nullptr;
    if (!grid || grid->rows() != s.rows || grid->cols() != s.cols)
        return {};
    const QRectF selected(QPointF(grid->xs[s.left()], grid->ys[s.top()]),
                          QPointF(grid->xs[s.right() + 1], grid->ys[s.bottom() + 1]));
    QList<QRectF> rects;
    for (const RowPart &part : rowParts(index)) {
        QRectF rect = selected.translated(part.origin);
        if (readActive())
            rect = rect.intersected(part.rect);
        if (!rect.isEmpty())
            rects.append(rect);
    }
    return rects;
}

void VisualView::setTableSelection(const TableSelection &selection)
{
    const QList<QRectF> before = selectionViewRects();
    m_tableSel = selection;
    const QList<QRectF> after = selectionViewRects();
    // Only what changes is painted again.
    if (!before.isEmpty() && !after.isEmpty()) {
        for (const QRectF &rect : before + after)
            viewport()->update(rect.adjusted(-3, -3, 3, 3).toAlignedRect());
    } else {
        viewport()->update();
    }
    // The table commands (the toolbar, the Table menu) act on the first cell.
    setTableTarget(selection.line + selection.at, selection.top(), selection.left());
    scheduleToolbarUpdate();
}

void VisualView::clearTableSelection()
{
    if (!m_tableSel.active)
        return;
    const QList<QRectF> shown = selectionViewRects();
    m_tableSel = {};
    m_tableDrag = {};
    if (!m_cellEditor)
        setTableTarget(-1);
    for (const QRectF &rect : shown)
        viewport()->update(rect.adjusted(-3, -3, 3, 3).toAlignedRect());
    if (shown.isEmpty())
        viewport()->update();
    scheduleToolbarUpdate();
}

md::TableInfo VisualView::selectionInfo()
{
    md::TableInfo info = tableAtCaret();
    if (!m_tableSel.active || !info.found)
        return info;
    const TableSelection &s = m_tableSel;
    const int line = s.line + s.at;
    using Op = md::TableOp;
    // Whether a command is accepted at a cell of the table.
    const auto allowed = [&](Op op, int row, int col) {
        const md::TableCell cell = tableCellOf(line, row, col);
        return cell.found && md::tableOpAvailable(tableInfoAt(cell.line, cell.start), op);
    };
    const bool allColumns = s.right() - s.left() + 1 >= s.cols;
    md::setTableOpAvailable(info, Op::RowAbove, allowed(Op::RowAbove, s.top(), s.left()));
    md::setTableOpAvailable(info, Op::RowBelow, allowed(Op::RowBelow, s.bottom(), s.left()));
    md::setTableOpAvailable(info, Op::ColumnLeft, allowed(Op::ColumnLeft, s.top(), s.left()));
    md::setTableOpAvailable(info, Op::ColumnRight, allowed(Op::ColumnRight, s.top(), s.right()));
    // (Deleting rows is about the last one: the header cannot be.)
    md::setTableOpAvailable(info, Op::DeleteRow, allowed(Op::DeleteRow, s.bottom(), s.left()));
    md::setTableOpAvailable(info, Op::DeleteColumn, !allColumns && allowed(Op::DeleteColumn, s.top(), s.left()));
    md::setTableOpAvailable(info, Op::SetCell, allowed(Op::SetCell, s.top(), s.left()));
    return info;
}

bool VisualView::selectionOperation(md::TableOp op)
{
    if (!tableSelectionValid())
        return false;
    const TableSelection s = m_tableSel;
    const int line = s.line + s.at;
    const int rows = s.bottom() - s.top() + 1;
    const int cols = s.right() - s.left() + 1;
    using Op = md::TableOp;
    bool done = false;
    switch (op) {
    case Op::RowAbove:
    case Op::ColumnLeft:
    case Op::DeleteRow:
    case Op::DeleteColumn:
    case Op::AlignNone:
    case Op::AlignLeft:
    case Op::AlignCenter:
    case Op::AlignRight:
    case Op::SetCell:
        done = editTableAt(line, op, s.top(), s.left(), {}, false, rows, cols);
        break;
    case Op::RowBelow:
        done = editTableAt(line, op, s.bottom(), s.left(), {}, false, rows, cols);
        break;
    case Op::ColumnRight:
        done = editTableAt(line, op, s.top(), s.right(), {}, false, rows, cols);
        break;
    default:
        done = editTable(op); // On the first cell.
        break;
    }
    if (done)
        m_model->flush(); // Show the new table now.
    clearTableSelection();
    scheduleToolbarUpdate();
    return done;
}

void VisualView::populateSelectionMenu(QMenu *menu)
{
    if (!m_tableSel.active)
        return;
    using Op = md::TableOp;
    const md::TableInfo info = selectionInfo();
    const int rows = m_tableSel.bottom() - m_tableSel.top() + 1;
    const int cols = m_tableSel.right() - m_tableSel.left() + 1;
    const auto add = [&](QMenu *to, const QString &title, Op op) {
        QAction *action = to->addAction(title, this, [this, op] { selectionOperation(op); });
        action->setEnabled(md::tableOpAvailable(info, op));
        return action;
    };
    add(menu, rows == 1 ? tr("Insert Row Above") : tr("Insert %1 Rows Above").arg(rows), Op::RowAbove);
    add(menu, rows == 1 ? tr("Insert Row Below") : tr("Insert %1 Rows Below").arg(rows), Op::RowBelow);
    add(menu, rows == 1 ? tr("Delete Row") : tr("Delete %1 Rows").arg(rows), Op::DeleteRow);
    menu->addSeparator();
    add(menu, cols == 1 ? tr("Insert Column Left") : tr("Insert %1 Columns Left").arg(cols), Op::ColumnLeft);
    add(menu, cols == 1 ? tr("Insert Column Right") : tr("Insert %1 Columns Right").arg(cols), Op::ColumnRight);
    add(menu, cols == 1 ? tr("Delete Column") : tr("Delete %1 Columns").arg(cols), Op::DeleteColumn);
    menu->addSeparator();
    QMenu *align = menu->addMenu(cols == 1 ? tr("Align Column") : tr("Align Columns"));
    align->setEnabled(md::tableOpAvailable(info, Op::AlignLeft));
    const struct
    {
        const char *title;
        Op op;
        md::TableAlignment alignment;
    } alignments[] = {{QT_TR_NOOP("Left"), Op::AlignLeft, md::TableAlignment::Left},
                      {QT_TR_NOOP("Center"), Op::AlignCenter, md::TableAlignment::Center},
                      {QT_TR_NOOP("Right"), Op::AlignRight, md::TableAlignment::Right},
                      {QT_TR_NOOP("None"), Op::AlignNone, md::TableAlignment::None}};
    for (const auto &a : alignments) {
        QAction *action = add(align, tr(a.title), a.op);
        action->setCheckable(true);
        action->setChecked(info.alignment == a.alignment);
    }
    menu->addSeparator();
    add(menu, tr("Clear Cells"), Op::SetCell);
    menu->addSeparator();
    populateTableMenu(menu->addMenu(tr("Table")));
}

void VisualView::contextMenuEvent(QContextMenuEvent *event)
{
    if (m_tableSel.active && tableSelectionValid()) {
        const QList<QRectF> rects = selectionViewRects();
        if (std::any_of(rects.begin(), rects.end(), [event](const QRectF &rect) { return rect.contains(event->pos()); })) {
            QMenu menu(this);
            populateSelectionMenu(&menu);
            addToContextMenu(&menu, event);
            menu.exec(event->globalPos());
            return;
        }
        clearTableSelection();
    }
    TextView::contextMenuEvent(event);
}

void VisualView::keyPressEvent(QKeyEvent *event)
{
    // Enter opens and closes the section whose summary the caret is on.
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
        && (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && toggleSectionAtCaret()) {
        event->accept();
        return;
    }
    if (readActive() && readKey(event))
        return;
    if (m_tableSel.active) {
        const auto mods = event->modifiers() & ~Qt::KeypadModifier;
        switch (event->key()) {
        case Qt::Key_Escape:
            clearTableSelection();
            event->accept();
            return;
        case Qt::Key_Delete:
        case Qt::Key_Backspace:
            if (mods == Qt::NoModifier) {
                selectionOperation(md::TableOp::SetCell);
                event->accept();
                return;
            }
            break;
        case Qt::Key_Shift:
        case Qt::Key_Control:
        case Qt::Key_Alt:
        case Qt::Key_AltGr:
        case Qt::Key_Meta:
        case Qt::Key_CapsLock:
            break;
        default:
            // Typing or moving the caret leaves the selection (a shortcut,
            // Ctrl+S, does not).
            if (!(mods & Qt::ControlModifier))
                clearTableSelection();
            break;
        }
    }
    typingKeyPress(event);
}

QRect VisualView::tableCellViewRect(int line, int row, int col)
{
    const int index = rowOfLine(line);
    if (index < 0 || index >= rowCount())
        return {};
    const Row r = this->row(index);
    const Render *render = r.rendered && r.firstLine == line ? memoized(r) : nullptr;
    const auto rect = render && render->block ? render->block->tableCellRect(row, col) : std::nullopt;
    if (!rect)
        return {};
    // (In columns: in the part of the table that has it.)
    const std::optional<RowPart> part = partOfTableAt(index, rect->center().y());
    return part ? rect->translated(part->origin).toAlignedRect() : QRect();
}

void VisualView::paintTableOverlay(QPaintEvent *event)
{
    const QList<QRectF> selected = m_tableSel.active && m_tableSel.revision == document()->revision()
                                       ? selectionViewRects()
                                       : QList<QRectF>();
    const bool shade = std::any_of(selected.begin(), selected.end(),
                                   [event](const QRectF &rect) { return rect.intersects(event->rect()); });
    const bool mark = m_tableHover.zone != TableZone::None && m_tableHover.area.intersects(event->rect());
    if (!shade && !mark)
        return;
    QPainter painter(viewport());
    painter.setClipRegion(event->region());
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor accent = theme::color(theme::Role::accent);
    if (shade) {
        QColor tint = theme::color(theme::Role::selection);
        tint.setAlpha(110);
        painter.setBrush(Qt::NoBrush);
        for (const QRectF &rect : selected) {
            painter.fillRect(rect, tint);
            painter.setPen(QPen(accent, 1.5));
            painter.drawRect(rect.adjusted(0.75, 0.75, -0.75, -0.75));
        }
    }
    if (mark) {
        painter.setPen(QPen(accent, 2));
        painter.drawLine(m_tableHover.from, m_tableHover.to);
        painter.setPen(Qt::NoPen);
        painter.setBrush(accent);
        painter.drawEllipse(m_tableHover.center, markRadius, markRadius);
        painter.setPen(QPen(theme::color(theme::Role::editor), 1.8, Qt::SolidLine, Qt::RoundCap));
        const QPointF c = m_tableHover.center;
        painter.drawLine(c + QPointF(-3, 0), c + QPointF(3, 0));
        painter.drawLine(c + QPointF(0, -3), c + QPointF(0, 3));
    }
}

void VisualView::focusInEvent(QFocusEvent *event)
{
    TextView::focusInEvent(event);
    m_hasFocus = true;
    scheduleToolbarUpdate();
    rebuildRows();
    viewport()->update();
}

void VisualView::focusOutEvent(QFocusEvent *event)
{
    TextView::focusOutEvent(event);
    // Context menus and the find bar take focus briefly; keep the block open
    // for those, close it when focus really moves elsewhere.
    if (event->reason() == Qt::PopupFocusReason)
        return;
    m_hasFocus = false;
    scheduleToolbarUpdate();
    rebuildRows();
    viewport()->update();
}

void VisualView::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::FontChange) {
        // Keep m_cache (keyed by font size) and zoom-independent caches
        // (formula shapes, diagram drawings, decoded pictures). Only
        // laid-out renders for visible blocks reflow lazily on demand.
        m_contextValid = false;
        m_itemMemo.clear();
        m_renderKeys.clear();
        m_blockRenderKeys.clear();
        m_fontChanged = true;
        takeFigureScales(); // (Another number of columns may fit.)
    }
    TextView::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        updateScrollMargins(); // (The column's characters are of the new size.)
}

// ---------------------------------------------------------------------------
// Rendered editing
//
// The caret of an editable view sits in rendered text as in a word
// processor: a click places it, typing goes in where it renders and the
// block renders again (from a parse of its own source; see liveRender).
// Every edit is checked before it is made: its block, parsed and rendered
// with it, must show what was typed (whitespace aside). An edit that fails
// that, or that rendered text cannot express (several blocks, joining two,
// several carets), opens the block as source and is made there; pictures
// and raw HTML take no typing until opened with a double click.

namespace {

// What a backslash escapes in Markdown (CommonMark's ASCII punctuation).
bool isAsciiPunctuation(QChar c)
{
    return QLatin1String("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~").contains(c);
}

bool isDelimiter(QChar c)
{
    return c == u'*' || c == u'_' || c == u'~' || c == u'`';
}

// Removes the source of rendered characters [from, to) (escapes included)
// from source; *at is where the first of them was.
QString removeRendered(const QString &rendered, const QString &source, int from, int to, int *at)
{
    const ScanBudget budget(source);
    std::vector<bool> removed(source.size(), false);
    int r = 0;
    for (int s = 0; s < source.size() && r < to; ++s) {
        const int end = matchEnd(rendered.at(r), source, s);
        if (end < 0) {
            s = skipHidden(rendered.at(r), source, s);
            continue;
        }
        if (end > s + 1) {
            // A picture: all of its source.
            for (int i = s; i < end && r >= from; ++i)
                removed[i] = true;
            ++r;
            s = end - 1;
            continue;
        }
        if (r >= from) {
            removed[s] = true;
            if (s > 0 && source.at(s - 1) == u'\\' && isAsciiPunctuation(source.at(s)))
                removed[s - 1] = true;
            const QChar typed = typedAs(rendered.at(r));
            for (int i = 0; i < typedExtra(rendered.at(r)) && s + 1 < source.size() && source.at(s + 1) == typed; ++i)
                removed[++s] = true;
        }
        ++r;
    }
    QString out;
    out.reserve(source.size());
    *at = -1;
    for (int s = 0; s < source.size(); ++s) {
        if (removed[s]) {
            if (*at < 0)
                *at = int(out.size());
            continue;
        }
        out += source.at(s);
    }
    if (*at < 0)
        *at = int(out.size());
    return out;
}

// Removes markup left empty at `*at` ("****", "``", "[](url)").
QString removeEmptyMarkup(QString source, int *at)
{
    for (int pass = 0; pass < 4; ++pass) {
        const int p = *at;
        if (p > 0 && p < source.size() && isDelimiter(source.at(p)) && source.at(p - 1) == source.at(p)) {
            int left = p;
            while (left > 0 && source.at(left - 1) == source.at(p))
                --left;
            int right = p;
            while (right < source.size() && source.at(right) == source.at(p))
                ++right;
            if (p - left == right - p) {
                source.remove(p, right - p);
                source.remove(left, p - left);
                *at = left;
                continue;
            }
        }
        if (p > 0 && source.at(p - 1) == u'[' && QStringView(source).mid(p).startsWith(QLatin1String("]("))) {
            int depth = 0;
            int close = -1;
            for (int i = p + 1; i < source.size() && close < 0; ++i) {
                if (source.at(i) == u'\n')
                    break;
                if (source.at(i) == u'(')
                    ++depth;
                else if (source.at(i) == u')' && --depth == 0)
                    close = i;
            }
            if (close > 0) {
                source.remove(p - 1, close - p + 2);
                *at = p - 1;
                continue;
            }
        }
        break;
    }
    return source;
}

// The line of `text` holding offset p: [*start, *end).
void lineAround(const QString &text, int p, int *start, int *end)
{
    *start = p > 0 ? int(text.lastIndexOf(u'\n', p - 1)) + 1 : 0;
    const int next = int(text.indexOf(u'\n', p));
    *end = next < 0 ? int(text.size()) : next;
}

} // namespace

int VisualView::Spot::offsetOf(int position) const
{
    if (block->kind() != RenderedBlock::Kind::Rich)
        return position - start;
    return renderedOffsetFor(text, source, position - start);
}

std::optional<VisualView::Spot> VisualView::spotAt(int position)
{
    const QTextBlock b = document()->findBlock(position);
    if (!b.isValid())
        return std::nullopt;
    const int index = rowOfLine(b.blockNumber());
    if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered || m_rows[index].span < 0)
        return std::nullopt;
    const Row r = m_rows[index].row;
    const Render *render = rendered(r);
    if (!render)
        return std::nullopt;
    Spot spot;
    spot.index = index;
    spot.lastIndex = index;
    spot.row = r;
    spot.start = document()->findBlockByNumber(r.firstLine).position();
    spot.source = render->source;
    spot.block = render->block;
    if (spot.block->kind() == RenderedBlock::Kind::Rich) {
        spot.text = spot.block->renderedText();
        spot.textual = render->textual && spot.block->tableCells().isEmpty();
        // (A long list's item is limited alone, as it renders alone.)
        spot.items = itemOfRow(index) != nullptr;
        // (A folded heading's row runs on over its section: typing opens it as source.)
        spot.editable = spot.textual && spot.source.size() <= liveEditChars
                        && r.lastLine - r.firstLine < liveEditLines && !m_rows[index].folded;
    }
    return spot;
}

std::optional<VisualView::Spot> VisualView::spotOverItems(int first, int last)
{
    const ItemRow *a = itemOfRow(first);
    const ItemRow *b = itemOfRow(last);
    if (!a || !b || a->list != b->list || first > last)
        return std::nullopt;
    Spot spot;
    spot.index = first;
    spot.lastIndex = last;
    spot.row = {m_rows[first].row.firstLine, m_rows[last].row.lastLine, true};
    spot.start = document()->findBlockByNumber(spot.row.firstLine).position();
    spot.source = m_model->sourceText(spot.row.firstLine, spot.row.lastLine);
    for (int i = first; i <= last; ++i) {
        const Render *render = rendered(m_rows[i].row);
        if (!render || render->block->kind() != RenderedBlock::Kind::Rich)
            return std::nullopt;
        // As the whole list's text: a line break between items.
        if (i > first)
            spot.text += u'\n';
        spot.text += render->block->renderedText();
        if (i == first)
            spot.block = render->block;
    }
    // Its cost is that of the items it covers (an edit of a selection).
    spot.textual = true;
    spot.items = true;
    spot.editable = true;
    return spot;
}

std::optional<VisualView::Spot> VisualView::spotFor(const QTextCursor &cursor)
{
    if (cursor.hasSelection()) {
        QTextDocument *doc = document();
        const int first = rowOfLine(doc->findBlock(cursor.selectionStart()).blockNumber());
        const int last = rowOfLine(doc->findBlock(cursor.selectionEnd()).blockNumber());
        if (first != last) {
            if (std::optional<Spot> spot = spotOverItems(first, last))
                return spot;
        }
    }
    return spotAt(cursor.position());
}

QString VisualView::itemsText(const core::Block &block, const QString &source, const RenderContext &ctx)
{
    const std::string_view html(block.html.data(), block.html.size());
    const ListItems items = ListItems::split(html);
    if (!items.ok)
        return {};
    // Each item's lines, as its row will have them (blank lines after it
    // included), from where each line of `source` starts.
    std::vector<int> starts{0};
    for (int i = 0; i < source.size(); ++i) {
        if (source.at(i) == u'\n')
            starts.push_back(i + 1);
    }
    const auto mathOf = [&](int i) {
        return i < int(block.inline_math.size())
                   ? QString::fromUtf8(block.inline_math[i].data(), qsizetype(block.inline_math[i].size()))
                   : QString();
    };
    QString text;
    for (size_t k = 0; k < items.items.size(); ++k) {
        const ListItems::Item &item = items.items[k];
        const size_t first = block.first_line + item.line;
        const size_t next = k + 1 < items.items.size() ? block.first_line + items.items[k + 1].line : starts.size();
        if (first >= starts.size() || next > starts.size())
            return {};
        const int from = starts[first];
        const int to = next < starts.size() ? starts[next] - 1 : int(source.size());
        QStringList math;
        const QString itemHtml = ListItems::itemHtml(html, item, int(block.first_line) + item.line, items.ordered, mathOf, &math);
        const Render render = itemRender(itemHtml, math, source.mid(from, to - from), ctx);
        if (render.block->kind() != RenderedBlock::Kind::Rich || !render.block->isRegularItem())
            return {};
        if (k > 0)
            text += u'\n';
        text += render.block->renderedText();
    }
    return text;
}

bool VisualView::rendersAs(const QString &source, int firstLine, const QString &expected, bool items)
{
    const RenderContext &ctx = renderContext();
    const rust::Vec<core::Block> &blocks = liveBlocks(source);
    // Where each line of the source starts, for the blocks' own sources.
    std::vector<int> starts{0};
    for (int i = 0; i < source.size(); ++i) {
        if (source.at(i) == u'\n')
            starts.push_back(i + 1);
    }
    const auto lineEnd = [&](size_t line) {
        return line + 1 < starts.size() ? starts[line + 1] - 1 : int(source.size());
    };
    QString text;
    for (const core::Block &b : blocks) {
        if (b.kind != core::BlockKind::Html || b.first_line >= starts.size())
            return false;
        const int from = starts[b.first_line];
        const int to = lineEnd(qMin<size_t>(b.last_line, starts.size() - 1));
        // A long list's items render one by one, as their rows will (the
        // last with the blank lines after it).
        if (items && blocks.size() == 1) {
            const QString itemText = itemsText(b, source, ctx);
            if (!itemText.isNull()) {
                text += itemText;
                text += u'\n';
                continue;
            }
        }
        const Render render = liveRender(b, source.mid(from, to - from), firstLine + int(b.first_line), ctx);
        if (!render.textual)
            return false;
        text += render.block->renderedText();
        text += u'\n';
    }
    return comparable(text) == comparable(expected);
}

void VisualView::applyEdit(int from, int to, const QString &text, int caret)
{
    const QTextCursor c = textCursor();
    if (c.hasSelection() || c.position() != from || to != from) {
        QTextCursor range(document());
        range.setPosition(from);
        range.setPosition(to, QTextCursor::KeepAnchor);
        setTextCursor(range);
    }
    // As typing does: one undo step with the typing around it.
    insertTextAtCarets(text);
    if (caret >= 0 && textCursor().position() != caret) {
        QTextCursor at(document());
        at.setPosition(qBound(0, caret, document()->characterCount() - 1));
        setTextCursor(at);
    }
}

namespace {

// The change between two versions of a row's source: [*from, *to) of the
// old one becomes *text; the common start goes no further than `hint`.
void changeBetween(const QString &before, const QString &after, int hint, int *from, int *to, QString *text)
{
    int pre = 0;
    const int maxPre = qMin(hint, int(qMin(before.size(), after.size())));
    while (pre < maxPre && before.at(pre) == after.at(pre))
        ++pre;
    int suf = 0;
    while (suf < before.size() - pre && suf < after.size() - pre
           && before.at(before.size() - 1 - suf) == after.at(after.size() - 1 - suf))
        ++suf;
    *from = pre;
    *to = int(before.size()) - suf;
    *text = after.mid(pre, after.size() - suf - pre);
}

} // namespace

bool VisualView::typeRendered(const QString &typed)
{
    const QTextCursor c = textCursor();
    const std::optional<Spot> spot = spotFor(c);
    if (!spot || !spot->editable)
        return false;
    const int ka = spot->offsetOf(c.selectionStart());
    const int kb = spot->offsetOf(c.selectionEnd());
    const QString expected = spot->text.left(ka) + typed + spot->text.mid(kb);
    QString base = spot->source;
    // Where the text may go in the source: the caret itself (after a space
    // typed at the end, say, which does not render), else where a caret
    // before rendered character ka goes (past the markers at a line's start).
    QList<int> candidates;
    if (c.hasSelection() && kb > ka) {
        int at = 0;
        base = removeRendered(spot->text, spot->source, ka, kb, &at);
        candidates.append(at);
    } else {
        candidates.append(c.position() - spot->start);
        const int canonical = caretSourceOffset(spot->text, spot->source, ka);
        if (canonical != candidates.first())
            candidates.append(canonical);
    }
    const bool math = m_model->parseOptions().math;
    for (const int p : std::as_const(candidates)) {
        int lineStart = 0;
        int lineEnd = 0;
        lineAround(base, p, &lineStart, &lineEnd);
        const QString line = base.mid(lineStart, lineEnd - lineStart);
        const QString escaped = escapeTyped(typed, line.left(p - lineStart), contentStartOf(line), math);
        const QString after = base.left(p) + escaped + base.mid(p);
        if (!rendersAs(after, spot->row.firstLine, expected, spot->items))
            continue;
        int from = 0;
        int to = 0;
        QString text;
        changeBetween(spot->source, after, c.hasSelection() ? int(spot->source.size()) : p, &from, &to, &text);
        applyEdit(spot->start + from, spot->start + to, text, spot->start + p + int(escaped.size()));
        return true;
    }
    return false;
}

bool VisualView::typeOnBlankLine(const QString &typed)
{
    const QTextCursor c = textCursor();
    const QTextBlock line = c.block();
    if (c.hasSelection() || !isBlank(line.text()))
        return false;
    // A paragraph of its own: blank lines around it.
    const QTextBlock prev = line.previous();
    const QTextBlock next = line.next();
    const bool blankBefore = !prev.isValid() || isBlank(prev.text());
    const bool blankAfter = !next.isValid() || isBlank(next.text());
    const QString escaped = escapeTyped(typed, QString(), 0, m_model->parseOptions().math);
    if (!rendersAs(escaped, line.blockNumber() + (blankBefore ? 0 : 1), typed))
        return false;
    const QString lead = blankBefore ? QString() : QStringLiteral("\n");
    applyEdit(line.position(), line.position() + line.length() - 1,
              lead + escaped + (blankAfter ? QString() : QStringLiteral("\n")),
              line.position() + int(lead.size() + escaped.size()));
    return true;
}

bool VisualView::deleteRendered(bool forward)
{
    const QTextCursor c = textCursor();
    const std::optional<Spot> spot = spotFor(c);
    if (!spot || !spot->editable)
        return false;
    const QString &text = spot->text;
    int ka = spot->offsetOf(c.selectionStart());
    int kb = spot->offsetOf(c.selectionEnd());
    if (!c.hasSelection() || ka == kb) {
        const int k = spot->offsetOf(c.position());
        // At the edge of a long list's item: joined with the item before
        // (after), over the line break between them.
        if (spot->items && spot->index == spot->lastIndex && (forward ? k >= text.size() : k <= 0)) {
            const int other = neighbourItem(spot->index, forward ? 1 : -1);
            const std::optional<Spot> both
                = other < 0 ? std::nullopt : spotOverItems(qMin(other, spot->index), qMax(other, spot->index));
            if (!both)
                return false;
            return joinItems(*both, forward ? int(text.size()) : int(both->text.size() - text.size()) - 1);
        }
        if (forward) {
            if (k >= text.size())
                return false;
            ka = k;
            kb = k + (text.at(k).isHighSurrogate() && k + 1 < text.size() ? 2 : 1);
        } else {
            if (k <= 0)
                return false;
            ka = k - (text.at(k - 1).isLowSurrogate() && k >= 2 ? 2 : 1);
            kb = k;
        }
        // Joining list items: the item after goes on the line of the one
        // before; the lines or paragraphs of a block: as source.
        for (int i = ka; i < kb; ++i) {
            if (isLineBreak(text.at(i)))
                return joinItems(*spot, i);
        }
    }
    const QString expected = text.left(ka) + text.mid(kb);
    int at = 0;
    const QString removed = removeRendered(text, spot->source, ka, kb, &at);
    int cleanAt = at;
    const QString cleaned = removeEmptyMarkup(removed, &cleanAt);
    for (const auto &[after, caret] : {std::pair(cleaned, cleanAt), std::pair(removed, at)}) {
        if (!rendersAs(after, spot->row.firstLine, expected, spot->items))
            continue;
        int from = 0;
        int to = 0;
        QString change;
        changeBetween(spot->source, after, caret, &from, &to, &change);
        applyEdit(spot->start + from, spot->start + to, change, spot->start + caret);
        return true;
    }
    return false;
}

bool VisualView::joinItems(const Spot &spot, int breakAt)
{
    const QString &text = spot.text;
    const QString &source = spot.source;
    if (breakAt < 0 || breakAt >= text.size() || !isLineBreak(text.at(breakAt)))
        return false;
    // The break is matched with the end of the first item's line; the next
    // line that is not blank is the second item's, which must start one.
    const int matched = matchOf(text, source, breakAt);
    if (matched < 0)
        return false;
    const int lineBreak = int(source.indexOf(u'\n', matched));
    if (lineBreak < 0)
        return false;
    int next = lineBreak + 1;
    int lineStart = 0;
    int lineEnd = 0;
    for (lineAround(source, next, &lineStart, &lineEnd); isBlank(source.mid(lineStart, lineEnd - lineStart));
         lineAround(source, next, &lineStart, &lineEnd)) {
        if (lineEnd >= source.size())
            return false;
        next = lineEnd + 1;
    }
    const md::ListLine item = md::parseListLine(source.mid(lineStart, lineEnd - lineStart));
    if (!item.valid || item.isQuote)
        return false;
    // From the end of the first item's last line that is not blank to the
    // second item's text: its marker and box go.
    int end = lineStart - 1;
    while (end > 0) {
        const int start = int(source.lastIndexOf(u'\n', end - 1)) + 1;
        if (!isBlank(source.mid(start, end - start)))
            break;
        end = start - 1;
    }
    if (end != lineBreak)
        return false;
    const int contentStart = lineStart + item.contentStart;
    const QString joined = source.left(end) + source.mid(contentStart);
    int skip = 1; // The break, and the box rendered after it.
    if (!item.box.isEmpty() && breakAt + 2 < text.size()
        && (text.at(breakAt + 1) == QChar(0x2610) || text.at(breakAt + 1) == QChar(0x2611)))
        skip += text.at(breakAt + 2).isSpace() ? 2 : 1;
    const QString expected = text.left(breakAt) + text.mid(breakAt + skip);
    if (!rendersAs(joined, spot.row.firstLine, expected, spot.items))
        return false;
    applyEdit(spot.start + end, spot.start + contentStart, QString(), spot.start + end);
    return true;
}

bool VisualView::enterRendered()
{
    const QTextCursor c = textCursor();
    const std::optional<Spot> spot = spotAt(c.position());
    if (!spot || !spot->editable || c.hasSelection())
        return false;
    const QString &source = spot->source;
    const int firstEnd = source.contains(u'\n') ? int(source.indexOf(u'\n')) : int(source.size());
    static const QRegularExpression atx(QStringLiteral("^ {0,3}#{1,6}(?:[ \\t]|$)"));
    static const QRegularExpression setext(QStringLiteral("\\n {0,3}(?:=+|-+)[ \\t]*$"));
    const bool heading = atx.match(QStringView(source).first(firstEnd)).hasMatch()
                         || (firstEnd < source.size() && !source.startsWith(u'>') && !md::parseListLine(source.left(firstEnd)).valid
                             && setext.match(source).hasMatch());
    const int k = spot->offsetOf(c.position());
    if (heading) {
        // A new paragraph after the heading, wherever the caret is in it.
        const QString after = source + QStringLiteral("\n\n");
        if (!rendersAs(after, spot->row.firstLine, spot->text))
            return false;
        const int end = spot->start + int(source.size());
        applyEdit(end, end, QStringLiteral("\n\n"), end + 2);
        return true;
    }
    QList<int> candidates{c.position() - spot->start};
    if (const int canonical = caretSourceOffset(spot->text, source, k); canonical != candidates.first())
        candidates.append(canonical);
    for (const int p : std::as_const(candidates)) {
        int lineStart = 0;
        int lineEnd = 0;
        lineAround(source, p, &lineStart, &lineEnd);
        // The list item the caret's line is in: its marker line, at or above.
        md::ListLine item;
        for (int at = lineStart; !item.valid || item.isQuote;) {
            int s = 0;
            int e = 0;
            lineAround(source, at, &s, &e);
            item = md::parseListLine(source.mid(s, e - s));
            if (item.valid && (!item.isQuote || s == lineStart))
                break;
            if (s == 0)
                break;
            at = s - 1;
        }
        QString insert;
        QString expected = spot->text;
        if (item.valid && !item.isQuote) {
            if (item.empty)
                return false; // Ending the list: as source.
            insert = QStringLiteral("\n") + item.nextPrefix();
            if (!item.box.isEmpty())
                expected.insert(k, QChar(0x2610)); // The new item's box.
        } else if (item.valid && item.isQuote) {
            // A new paragraph in the quote.
            insert = QStringLiteral("\n") + item.lead.trimmed() + QStringLiteral("\n") + item.lead;
        } else {
            insert = QStringLiteral("\n\n");
        }
        const QString after = source.left(p) + insert + source.mid(p);
        if (!rendersAs(after, spot->row.firstLine, expected, spot->items))
            continue;
        applyEdit(spot->start + p, spot->start + p, insert, spot->start + p + int(insert.size()));
        return true;
    }
    return false;
}

void VisualView::moveRendered(int key, bool select)
{
    const QTextCursor c = textCursor();
    const std::optional<Spot> spot = spotAt(c.position());
    const bool onChip = spot && spot->block->kind() == RenderedBlock::Kind::Chip;
    if (!spot || (spot->block->kind() != RenderedBlock::Kind::Rich && !onChip))
        return;
    const QString &text = spot->text;
    const int n = int(text.size());
    const int k = spot->offsetOf(c.position());
    int target = -1;
    const auto rowEdge = [&](int direction) {
        // The nearest block in that direction (blank lines skipped): its
        // end going back, its start going on.
        for (int i = spot->index + direction; i >= 0 && i < int(m_rows.size()); i += direction) {
            if (m_rows[i].span < 0 || isSectionEnd(i))
                continue;
            const Row r = m_rows[i].row;
            QTextDocument *doc = document();
            if (!r.rendered) {
                const QTextBlock b = doc->findBlockByNumber(direction < 0 ? r.lastLine : r.firstLine);
                return direction < 0 ? b.position() + b.length() - 1 : b.position();
            }
            const Render *render = rendered(r);
            if (!render)
                continue;
            const int start = doc->findBlockByNumber(r.firstLine).position();
            if (render->block->kind() == RenderedBlock::Kind::Rich) {
                const QString t = render->block->renderedText();
                return start + caretSourceOffset(t, render->source, direction < 0 ? int(t.size()) : 0);
            }
            // A chip is one unit, whichever way it is entered.
            if (render->block->kind() == RenderedBlock::Kind::Chip)
                return start;
            return direction < 0 ? start + int(render->source.size()) : start;
        }
        return -1;
    };
    if (onChip) {
        // On a chip (the caret at the start of its block) the arrows go on to
        // the block before or after it.
        const int direction = key == Qt::Key_Left || key == Qt::Key_Up ? -1
                              : key == Qt::Key_Right || key == Qt::Key_Down ? 1
                                                                            : 0;
        if (direction == 0)
            return;
        target = rowEdge(direction);
        if (target < 0)
            return;
        QTextCursor moved = c;
        moved.setPosition(target, select ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
        setTextCursor(moved);
        return;
    }
    switch (key) {
    case Qt::Key_Left:
    case Qt::Key_Right: {
        const bool left = key == Qt::Key_Left;
        if (!select && c.hasSelection()) {
            target = left ? c.selectionStart() : c.selectionEnd();
            break;
        }
        if (left) {
            if (k > 0)
                target = spot->positionOf(k - (k >= 2 && text.at(k - 1).isLowSurrogate() ? 2 : 1));
            else
                target = rowEdge(-1);
        } else {
            if (k < n)
                target = spot->positionOf(k + (k + 1 < n && text.at(k).isHighSurrogate() ? 2 : 1));
            else
                target = rowEdge(1);
        }
        break;
    }
    case Qt::Key_Home:
    case Qt::Key_End: {
        auto [start, end] = spot->block->lineAt(k);
        // A wrapped line ends with the space it wrapped at.
        // One that divides a word ends where the next line starts, and the
        // caret is drawn there: to stay on the line it stops before the last
        // letter, as in Qt's own editors. A selection takes that letter in.
        if (end > start && end < n && !isLineBreak(text.at(end))
            && (text.at(end - 1).isSpace() || (!select && end - start > 1)))
            --end;
        target = spot->positionOf(key == Qt::Key_Home ? start : end);
        break;
    }
    case Qt::Key_Up:
    case Qt::Key_Down: {
        const int direction = key == Qt::Key_Up ? -1 : 1;
        const std::optional<QRectF> caret = spot->block->caretRect(k);
        if (!caret)
            return;
        const qreal x = m_verticalPosition == c.position() && m_verticalX >= 0 ? m_verticalX : caret->left();
        // Just past this line; if that is the space between two lines, which
        // belongs to neither, a line further.
        for (const qreal step : {qreal(1), caret->height()}) {
            const qreal y = direction < 0 ? caret->top() - step : caret->bottom() + step;
            if (target >= 0 || (direction < 0 && caret->top() < 1) || y >= spot->block->height())
                break;
            const int hit = spot->block->hitTestInLine(QPointF(x, qMax<qreal>(0, y)));
            const std::optional<QRectF> to = hit >= 0 ? spot->block->caretRect(hit) : std::nullopt;
            if (to && (direction < 0 ? to->top() < caret->top() - 0.5 : to->top() > caret->top() + 0.5))
                target = spot->positionOf(spot->block->hitTestInLine(QPointF(x, to->center().y())));
        }
        for (int i = spot->index + direction; target < 0 && i >= 0 && i < int(m_rows.size()); i += direction) {
            if (m_rows[i].span < 0 || isSectionEnd(i))
                continue;
            const Row r = m_rows[i].row;
            const QTextBlock first = document()->findBlockByNumber(r.firstLine);
            if (!r.rendered) {
                target = first.position();
                break;
            }
            const Render *render = rendered(r);
            if (!render)
                continue;
            const RenderedBlock *block = render->block.get();
            if (block->kind() == RenderedBlock::Kind::Rich) {
                const QString t = block->renderedText();
                const std::optional<QRectF> edge = block->caretRect(direction < 0 ? int(t.size()) : 0);
                const qreal ty = edge ? edge->center().y() : 0;
                target = first.position() + caretSourceOffset(t, render->source, qMax(0, block->hitTestInLine(QPointF(x, ty))));
            } else {
                target = hitTestRenderedRow(r, QPointF(x, direction < 0 ? qMax<qreal>(0, block->height() - 1) : 0));
            }
        }
        if (target < 0)
            return;
        QTextCursor moved = c;
        moved.setPosition(target, select ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
        setTextCursor(moved);
        m_verticalX = x;
        m_verticalPosition = textCursor().position();
        return;
    }
    default:
        return;
    }
    if (target < 0)
        return;
    QTextCursor moved = c;
    moved.setPosition(target, select ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
    setTextCursor(moved);
}

void VisualView::openBlockAtCaret()
{
    if (isReadOnly())
        return;
    m_sourceOpen = true;
    m_openLines.clear(); // Not a caret move out of them: see rebuildRows.
    if (isVisible())
        rebuildRows();
    scheduleToolbarUpdate();
    viewport()->update();
}

void VisualView::closeBlocks()
{
    if (!m_sourceOpen)
        return;
    m_sourceOpen = false;
    m_openLines.clear();
    if (isVisible())
        rebuildRows();
    scheduleToolbarUpdate();
    viewport()->update();
}

void VisualView::openAndForward(QKeyEvent *event, int caret)
{
    if (caret >= 0) {
        QTextCursor at(document());
        at.setPosition(qBound(0, caret, document()->characterCount() - 1));
        setTextCursor(at);
    }
    openBlockAtCaret();
    TextView::keyPressEvent(event);
}

bool VisualView::renderedKey(QKeyEvent *event)
{
    if (isReadOnly() || m_sourceOpen)
        return false;
    const auto mods = event->modifiers() & ~Qt::KeypadModifier;
    const bool shift = mods & Qt::ShiftModifier;
    const bool ctrl = mods & Qt::ControlModifier;
    const bool alt = mods & Qt::AltModifier;
    const int key = event->key();
    const QString text = event->text();
    // As TextView takes text: AltGr arrives as Ctrl+Alt on Windows.
    const bool typing = !text.isEmpty() && text.at(0).isPrint() && (!ctrl || alt) && !(alt && !ctrl);
    const bool erase = key == Qt::Key_Backspace || (key == Qt::Key_Delete && !(shift && !ctrl));
    const bool enter = key == Qt::Key_Return || key == Qt::Key_Enter;
    const bool tab = (key == Qt::Key_Tab || key == Qt::Key_Backtab) && !ctrl && !alt;
    const bool edit = typing || erase || enter || tab;
    // Several carets: their edits are made in the source.
    if (cursorCount() > 1) {
        if (!edit)
            return false;
        openAndForward(event);
        return true;
    }
    const QTextCursor c = textCursor();
    const std::optional<Spot> spot = spotFor(c);
    if (!spot) {
        // A blank line (shown as source for the caret) or source lines.
        if (typing && typeOnBlankLine(text))
            return true;
        if (edit && c.hasSelection() && spotAt(c.anchor())) {
            openAndForward(event);
            return true;
        }
        return false;
    }
    const bool inRow = c.selectionStart() >= spot->start && c.selectionEnd() <= spot->start + spot->source.size();
    const bool rich = spot->block->kind() == RenderedBlock::Kind::Rich;
    const bool onChip = spot->block->kind() == RenderedBlock::Kind::Chip;
    if (!ctrl && !alt && (rich || onChip) && inRow
        && (key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Up || key == Qt::Key_Down
            || key == Qt::Key_Home || key == Qt::Key_End)) {
        moveRendered(key, shift);
        return true;
    }
    if (!edit)
        return false;
    // A selection over more than one block: edited as source.
    if (!inRow) {
        openAndForward(event);
        return true;
    }
    if (onChip) {
        // Enter opens it; a chip takes no typing.
        if (enter && !ctrl && !alt && !shift)
            setFolded(spot->row.firstLine, false);
        return true;
    }
    // Enter at the end of a folded heading opens its section, then makes the
    // new line as it does in a heading.
    if (enter && !ctrl && !alt && !shift && m_rows[spot->index].folded && spot->offsetOf(c.position()) >= spot->text.size()) {
        removeFold(spot->row.firstLine);
        foldsChanged();
        return renderedKey(event);
    }
    if (!spot->editable) {
        // Tab moves between the cells of a table, as in source.
        if (tab && tableAtCaret().found)
            return false;
        // Pictures (math, diagrams) and raw HTML take no typing until
        // opened (a double click): where it would go is not known.
        const bool table = rich && !spot->block->tableCells().isEmpty();
        if (spot->block->kind() == RenderedBlock::Kind::Image || spot->block->kind() == RenderedBlock::Kind::Empty
            || (rich && !table && !spot->textual))
            return true;
        // Code, front matter, tables and long text: their source.
        openAndForward(event);
        return true;
    }
    if (typing) {
        if (!typeRendered(text))
            openAndForward(event);
        return true;
    }
    if (erase) {
        const bool forward = key == Qt::Key_Delete;
        if (!ctrl && deleteRendered(forward))
            return true;
        // At the start (end) of the block: joined with the one before
        // (after), in source. (A long list's item that is not its first or
        // last is inside the block.)
        const int k = spot->offsetOf(c.position());
        const bool blockStart = !spot->items || neighbourItem(spot->index, -1) < 0;
        const bool blockEnd = !spot->items || neighbourItem(spot->lastIndex, 1) < 0;
        if (!ctrl && !c.hasSelection() && !forward && k == 0 && blockStart)
            openAndForward(event, spot->start);
        else if (!ctrl && !c.hasSelection() && forward && k >= spot->text.size() && blockEnd)
            openAndForward(event, spot->start + int(spot->source.size()));
        else
            openAndForward(event);
        return true;
    }
    if (enter && !ctrl && !shift && enterRendered())
        return true;
    openAndForward(event);
    return true;
}

void VisualView::typingKeyPress(QKeyEvent *event)
{
    const auto mods = event->modifiers() & ~Qt::KeypadModifier;
    if (event->key() == Qt::Key_Escape && mods == Qt::NoModifier && m_sourceOpen && !isReadOnly()) {
        closeBlocks();
        return;
    }
    if (event->key() != Qt::Key_Up && event->key() != Qt::Key_Down)
        m_verticalX = -1;
    if (renderedKey(event))
        return;
    TextView::keyPressEvent(event);
    // (From lines of source, a code box: past the end tags of foldable
    // sections, which show as nothing.)
    if (event->key() != Qt::Key_Up && event->key() != Qt::Key_Down)
        return;
    for (int last = -1; !m_sourceOpen && !isReadOnly() && cursorCount() == 1;) {
        const int position = textCursor().position();
        if (position == last || !isSectionEnd(rowOfLine(textCursor().blockNumber())))
            break;
        last = position;
        TextView::keyPressEvent(event);
    }
}

void VisualView::inputMethodEvent(QInputMethodEvent *event)
{
    if (!isReadOnly() && !m_sourceOpen && cursorCount() == 1) {
        const std::optional<Spot> spot = spotAt(textCursor().position());
        const QString commit = event->commitString();
        if (event->preeditString().isEmpty() && event->replacementLength() == 0 && !commit.isEmpty()) {
            if ((spot && spot->editable && typeRendered(commit)) || (!spot && typeOnBlankLine(commit))) {
                event->accept();
                return;
            }
        }
        // Composing (or what rendered text cannot take): in the source.
        if (spot && (!commit.isEmpty() || !event->preeditString().isEmpty()))
            openBlockAtCaret();
    }
    TextView::inputMethodEvent(event);
}

bool VisualView::event(QEvent *event)
{
    if (event->type() == QEvent::KeyPress && readActive()) {
        // In columns, a key that takes the caret to another column says so.
        readKeyStarting(static_cast<QKeyEvent *>(event));
        const bool done = TextView::event(event);
        readKeyDone();
        return done;
    }
    // Esc closes an open block before any window shortcut sees it.
    if (event->type() == QEvent::ShortcutOverride && m_sourceOpen && !isReadOnly()) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape && (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
            event->accept();
            return true;
        }
    }
    return TextView::event(event);
}

void VisualView::editStarting()
{
    // The lines this edit starts in (whole blocks): their blocks render
    // live (see rebuildRows).
    if (!isVisible())
        return;
    const bool spans = m_model->hasUsableSpans() && !m_model->isAwaitingParse();
    QTextDocument *doc = document();
    int first = INT_MAX;
    int last = -1;
    for (const CaretRange &c : caretRanges()) {
        int from = doc->findBlock(c.start()).blockNumber();
        int to = doc->findBlock(c.end()).blockNumber();
        if (spans) {
            if (const int s = m_model->spanAt(from); s >= 0)
                from = m_model->spans()[s].first;
            if (const int s = m_model->spanAt(to); s >= 0)
                to = m_model->spans()[s].last;
        }
        first = qMin(first, from);
        last = qMax(last, to);
    }
    if (last < 0)
        return;
    m_liveStart = QTextCursor(doc->findBlockByNumber(first));
    m_liveStart.setKeepPositionOnInsert(true);
    m_liveEnd = QTextCursor(doc->findBlockByNumber(qMin(last, doc->blockCount() - 1)));
    m_liveEnd.movePosition(QTextCursor::EndOfBlock);
}

void VisualView::reloadAppends()
{
    // What comes in shows rendered at once, from a parse of its own, where
    // the document's takes a while (see liveLines); a small one is parsed
    // again right after the reload.
    if (!isVisible() || document()->characterCount() <= MarkdownModel::backgroundParseChars
        || !m_model->hasUsableSpans() || m_model->isAwaitingParse())
        return;
    const int line = qMax(0, lastTextLine());
    int first = line;
    if (const int s = m_model->spanAt(line); s >= 0)
        first = m_model->spans()[s].first;
    m_liveStart = QTextCursor(document()->findBlockByNumber(first));
    m_liveStart.setKeepPositionOnInsert(true);
    m_liveEnd = QTextCursor(document());
    m_liveEnd.movePosition(QTextCursor::End);
}

bool VisualView::blankAt(const QPointF &point)
{
    QPointF origin;
    const int index = rowAtPoint(point, &origin);
    if (index < 0 || index >= int(m_rows.size()) || m_rows[index].span < 0)
        return true;
    const qreal left = origin.x() + wideOffset(index);
    return point.x() < left || point.x() > left + textWidth();
}

void VisualView::typingMousePress(QMouseEvent *event)
{
    // A click on blank space shows everything rendered (the caret goes
    // where the click puts it; nothing opens).
    if (event->button() == Qt::LeftButton && m_sourceOpen && blankAt(event->position())) {
        m_sourceOpen = false;
        m_openLines.clear();
    }
    m_verticalX = -1;
    TextView::mousePressEvent(event);
}

void VisualView::typingMouseDoubleClick(QMouseEvent *event)
{
    // A double click on a rendered block opens it as source, the caret where
    // the click was (in source, a double click selects a word).
    if (event->button() == Qt::LeftButton && !isReadOnly()) {
        QPointF origin;
        const int index = rowAtPoint(event->position(), &origin);
        const Row r = index >= 0 ? row(index) : Row();
        if (index >= 0 && r.rendered && spanForRow(r) >= 0) {
            const QPointF point = event->position() - origin;
            const RenderedBlock *block = renderedForRow(r);
            // Links and task boxes act on the first click alone.
            if (block && !block->anchorAt(point).isEmpty())
                return;
            const int position = hitTestRenderedRow(r, point);
            m_pendingCell = {};
            closeCellEditor(TableCellEditor::Exit::Commit);
            m_sourceOpen = true;
            m_openLines.clear();
            QTextCursor at(document());
            at.setPosition(qBound(0, position, document()->characterCount() - 1));
            setTextCursor(at);
            rebuildRows();
            // (The block takes other room as source: in columns its caret may
            // have gone past the last one, pointed at or not.)
            const QScopedValueRollback pointing(m_readPointing, false);
            ensureCursorVisible();
            return;
        }
    }
    TextView::mouseDoubleClickEvent(event);
}

} // namespace vn
