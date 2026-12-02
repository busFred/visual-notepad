#include "print/MarkdownPrint.h"

#include "Settings.h"
#include "Theme.h"
#include "markdown/BlockRenderer.h"
#include "markdown/Folding.h"
#include "markdown/MarkdownModel.h"
#include "markdown/RemoteImages.h"
#include "markdown/VisualView.h"

#include <QElapsedTimer>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QPainter>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTextDocumentFragment>
#include <QUrl>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace vn::print {

namespace {

// The rendering's units: 96 a inch, as the screen's pixels the renderer's
// sizes (paddings, rules, the gaps of blank lines) are made for.
constexpr qreal unitsPerInch = 96;
// Pictures and diagrams are kept at this many pixels a unit: 384 an inch.
constexpr qreal pictureRatio = 4;
// The Visual view's gap for a blank line between blocks (VisualView.cpp).
constexpr qreal gapRowFactor = 0.6;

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

// A row: a block, or a blank line between blocks (block.kind Hidden and
// gap set), at the width of a column.
struct MarkdownSource::Row
{
    int firstLine = 0;
    int lastLine = 0;
    bool gap = false;
    core::Block block;
    std::shared_ptr<RenderedBlock> rendered;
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
    bool rule = false;       // A thematic break
    int equation = 0;        // A display equation: its number (from 1)
};

struct MarkdownSource::Page
{
    std::vector<md::Column> columns;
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
    int minPieceLines(int row) override { return rendered(row).kind == md::RowKind::Table ? 1 : 2; }
    bool breaksPageBefore(int row) override
    {
        const Row &r = at(row);
        const Options &options = m_source->m_options;
        return (options.breakBeforeTopHeading && r.topHeading) || (options.breakAtRules && r.rule);
    }

    // The top of the visual line that has the start of a source line, by the
    // block's line anchors.
    int yOfLine(int row, int line) override
    {
        const Row &r = at(row);
        if (!r.rendered || line <= r.firstLine)
            return 0;
        qreal y = 0;
        for (const auto &[offset, top] : r.rendered->lineAnchors()) {
            if (offset > line - r.firstLine)
                break;
            y = top * r.scale;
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
    , m_context(std::make_unique<RenderContext>())
{
    m_lineStarts.push_back(0);
    for (qsizetype i = text.indexOf(u'\n'); i >= 0; i = text.indexOf(u'\n', i + 1))
        m_lineStarts.push_back(int(i + 1));
    m_title = titleOf(text);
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
}

bool MarkdownSource::isPending() const
{
    return std::any_of(m_rows.begin(), m_rows.end(), [](const Row &row) { return row.pending; });
}

void MarkdownSource::picturesArrived()
{
    if (isPending())
        m_arrived = true;
}

QList<QUrl> MarkdownSource::downloading() const
{
    QList<QUrl> result;
    if (!m_options.remoteImages)
        return result;
    QSet<QString> seen;
    const RemoteImages &remote = RemoteImages::instance();
    for (const Row &row : m_rows) {
        if (!row.pending || !row.rendered)
            continue;
        for (const QString &address : row.rendered->remoteUrls()) {
            if (seen.contains(address))
                continue;
            seen.insert(address);
            const QUrl url(address);
            if (remote.state(url) == RemoteImages::State::Loading)
                result.append(url);
        }
    }
    return result;
}

QString MarkdownSource::withLinkAddresses(const QString &html, QStringList *added)
{
    if (!html.contains(QLatin1String("<a ")))
        return html;
    static const QRegularExpression link(QStringLiteral("<a\\s[^>]*?href=\"([^\"]*)\"[^>]*>(.*?)</a>"),
                                         QRegularExpression::DotMatchesEverythingOption);
    QString out;
    qsizetype at = 0;
    for (auto it = link.globalMatch(html); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        out += QStringView(html).mid(at, m.capturedEnd() - at);
        at = m.capturedEnd();
        // The address as written (the attribute's entities decoded).
        const QString href = QTextDocumentFragment::fromHtml(m.captured(1)).toPlainText().trimmed();
        if (href.isEmpty() || href.startsWith(u'#'))
            continue;
        const QString text = QTextDocumentFragment::fromHtml(m.captured(2)).toPlainText().trimmed();
        const QString shown = QUrl::fromPercentEncoding(href.toUtf8());
        // An autolink: its text is the address, perhaps without the scheme
        // that linkify or the mail link added.
        static const QRegularExpression scheme(QStringLiteral("^(?:[a-zA-Z][a-zA-Z0-9+.-]*://|mailto:)"));
        QString bare = shown;
        bare.remove(scheme);
        if (!text.isEmpty() && (text == href || text == shown || text == bare))
            continue;
        out += QStringLiteral(" (") + shown.toHtmlEscaped() + u')';
        if (added)
            added->append(QStringLiteral(" (") + shown + u')');
    }
    out += QStringView(html).mid(at);
    return out;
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
    const QString selection = document.mid(from, to - from);
    // Reference links and footnotes are written in brackets.
    if (!selection.contains(u'['))
        return selection;

    std::vector<int> starts{0};
    for (qsizetype i = document.indexOf(u'\n'); i >= 0; i = document.indexOf(u'\n', i + 1))
        starts.push_back(int(i + 1));
    const auto lineStart = [&](size_t line) { return line < starts.size() ? starts[line] : int(document.size()); };

    // The definitions outside the selection: of links (hidden blocks) and of footnotes.
    QString links;
    QList<std::pair<QString, QString>> notes; // (name, definition)
    static const QRegularExpression linkDefinition(QStringLiteral("^ {0,3}\\[(?!\\^)"));
    for (const core::Block &block : parseBlocks(document)) {
        const int begin = lineStart(block.first_line);
        const int end = lineStart(block.last_line + 1);
        if (begin >= from && end <= to)
            continue; // Part of the selection already.
        QString definition = document.mid(begin, end - begin);
        if (!definition.endsWith(u'\n'))
            definition += u'\n';
        if (block.kind == core::BlockKind::Hidden) {
            if (linkDefinition.match(definition).hasMatch())
                links += definition;
        } else if (const QString name = footnoteName(htmlOf(block)); !name.isEmpty()) {
            notes.append({name, definition});
        }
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
                for (const QString &name : footnotesUsed(html)) {
                    if (!used.contains(name))
                        used.append(name);
                }
            } else if (const QString name = footnoteName(html); !name.isEmpty()) {
                uses.insert(name, footnotesUsed(html));
            }
        }
        for (qsizetype i = 0; i < used.size(); ++i) {
            for (const QString &name : uses.value(used.at(i))) {
                if (!used.contains(name))
                    used.append(name);
            }
        }
    }
    QStringList parts;
    for (const QString &name : std::as_const(used)) {
        const auto it = std::find_if(notes.cbegin(), notes.cend(), [&](const auto &note) { return note.first == name; });
        if (it != notes.cend())
            parts.append(it->second);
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
    ctx.width = width;
    ctx.devicePixelRatio = pictureRatio;
    // A dark diagram on white paper would waste ink: the light one instead.
    const QString mermaid = Settings::instance().text(key::mermaidTheme);
    ctx.mermaidTheme = mermaid == QLatin1String("dark") ? QStringLiteral("default") : mermaid;
    // The web pictures of a document the user agreed to, as the Visual view
    // shows them: those not in yet are downloaded, and waited for.
    ctx.allowRemoteImages = options.remoteImages;
    ctx.requestRemoteImages = options.remoteImages;
    // Pictures fit the column, and its height (with room around them).
    ctx.figureWidth = 0;
    ctx.figureHeight = qMax<qreal>(base, height - RenderedBlock::stripHeight(ctx) - 2 * base * ctx.lineHeight);
    ctx.overflow = false;
    ctx.picturesLater = false;
    return ctx;
}

void MarkdownSource::render(Row &row, const RenderContext &context)
{
    if (row.gap)
        return;
    RenderContext ctx = context;
    core::Block block = row.block;
    row.added.clear();
    if (m_options.linkAddresses && row.addresses) {
        const QString html = QString::fromUtf8(block.html.data(), qsizetype(block.html.size()));
        const QString linked = withLinkAddresses(html, &row.added);
        const QByteArray utf8 = linked.toUtf8();
        block.html = rust::String(utf8.constData(), size_t(utf8.size()));
    }
    if (!m_options.taskBoxes && row.tasks) {
        // The boxes (and the space after them) left out: the items' text only.
        static const QRegularExpression box(QStringLiteral("<a class=\"task\" href=\"vn-task:[0-9]*\">[^<]*</a> ?"));
        QString html = QString::fromUtf8(block.html.data(), qsizetype(block.html.size()));
        html.remove(box);
        const QByteArray utf8 = html.toUtf8();
        block.html = rust::String(utf8.constData(), size_t(utf8.size()));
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
    row.rendered = RenderedBlock::create(block, source, ctx);
    ++m_renderCount;
    const RenderedBlock &b = *row.rendered;
    row.pending = b.isPending();
    row.scale = b.contentWidth() > ctx.width + 0.5 ? ctx.width / b.contentWidth() : 1;
    row.height = qCeil(b.height() * row.scale);
    const RenderedBlock::Breaks &breaks = b.breaks();
    const auto scaled = [&](const QList<int> &list) {
        QList<int> result;
        result.reserve(list.size());
        for (const int y : list)
            result.append(qRound(y * row.scale));
        return result;
    };
    row.tops = breaks.lineTops.isEmpty() ? QList<int>{0} : scaled(breaks.lineTops);
    row.tops.front() = 0;
    row.cuts = scaled(breaks.cuts);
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
    else if (fold == folding::FoldKind::Heading)
        row.kind = md::RowKind::Heading;
    else if (fold == folding::FoldKind::Table || fold == folding::FoldKind::Figure
             || fold == folding::FoldKind::Equation)
        row.kind = md::RowKind::Unbreakable;
    else
        row.kind = md::RowKind::Normal;
}

qreal MarkdownSource::equationRoom() const
{
    // Up to three digits, and a space before.
    const QFontMetricsF metrics(m_context->font);
    return metrics.horizontalAdvance(QStringLiteral(" (999)"));
}

QString MarkdownSource::sourceOf(const Row &row) const
{
    const int from = m_lineStarts[size_t(row.firstLine)];
    const int to = size_t(row.lastLine + 1) < m_lineStarts.size() ? m_lineStarts[size_t(row.lastLine + 1)] - 1
                                                                   : int(m_text.size());
    QString source = m_text.mid(from, to - from);
    source.remove(u'\r');
    return source;
}

void MarkdownSource::parse()
{
    m_parsed = true;
    m_rows.clear();
    m_lineToRow.assign(m_lineStarts.size(), 0);
    const QByteArray utf8 = m_text.toUtf8();
    core::RenderOptions parsing = MarkdownModel::options();
    if (m_options.frontMatter == FrontMatter::Hide)
        parsing.front_matter = 0;
    else if (m_options.frontMatter == FrontMatter::Table)
        parsing.front_matter = 2;
    const rust::Vec<core::Block> blocks = core::blocks(rust::Str(utf8.constData(), utf8.size()), parsing);
    const int lines = int(m_lineStarts.size());
    int equations = 0;
    // The Visual view's gap for each blank line (its height is set by
    // beginPaginate, from the font).
    const auto gapRow = [&](int line) {
        m_lineToRow[size_t(line)] = int(m_rows.size());
        Row row;
        row.firstLine = row.lastLine = line;
        row.gap = true;
        row.stale = false;
        row.kind = md::RowKind::Gap;
        row.tops = {0};
        m_rows.push_back(std::move(row));
    };
    int line = 0;
    m_rows.reserve(blocks.size() * 2);
    for (const core::Block &block : blocks) {
        const int first = qBound(0, int(block.first_line), lines - 1);
        const int last = qBound(first, int(block.last_line), lines - 1);
        if (first < line)
            continue;
        // Link definitions added after a selection: nothing on paper.
        if (m_addedLine >= 0 && first >= m_addedLine && block.kind == core::BlockKind::Hidden)
            continue;
        while (line < first)
            gapRow(line++);
        Row row;
        row.firstLine = first;
        row.lastLine = last;
        row.block = block;
        if (block.kind != core::BlockKind::Hidden) {
            row.figures = RenderedBlock::mayHaveFigure(sourceOf(row));
            if (block.kind == core::BlockKind::Html) {
                const std::string_view html(block.html.data(), block.html.size());
                if (html.find("<a ") != std::string_view::npos) {
                    const QString text = QString::fromUtf8(html.data(), qsizetype(html.size()));
                    row.addresses = withLinkAddresses(text) != text;
                }
                row.tasks = html.find("<a class=\"task\"") != std::string_view::npos;
                row.topHeading = html.starts_with("<h1>") || html.starts_with("<h1 ");
                row.rule = html.starts_with("<hr");
            } else if (block.kind == core::BlockKind::Math) {
                row.equation = ++equations;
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
}

MarkdownSource::Row &MarkdownSource::rendered(int index)
{
    Row &row = m_rows[size_t(index)];
    if (row.stale) {
        render(row, *m_context);
        row.stale = false;
    }
    return row;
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

    // What has to be rendered again. (Front matter is parsed differently;
    // page breaks before headings change only the layout.)
    if (m_parsed && m_laidOut.frontMatter != m_options.frontMatter)
        m_parsed = false;
    Options linked = m_laidOut;
    linked.linkAddresses = m_options.linkAddresses;
    linked.breakBeforeTopHeading = m_options.breakBeforeTopHeading;
    linked.breakAtRules = m_options.breakAtRules;
    const bool all = !m_parsed || !(linked == m_options) || m_renderedWidth != width;
    bool changed = all || m_laidOut.breakBeforeTopHeading != m_options.breakBeforeTopHeading;
    if (!m_parsed)
        parse();
    if (!all && m_laidOut.breakAtRules != m_options.breakAtRules) {
        changed = true;
        for (Row &row : m_rows)
            row.stale = row.stale || row.rule;
    }
    if (all) {
        const int gapHeight = qCeil(proportionBase(ctx.font) * ctx.lineHeight * gapRowFactor);
        for (Row &row : m_rows) {
            if (row.gap)
                row.height = gapHeight;
            else
                row.stale = true;
        }
    } else {
        // Pictures and diagrams fit the column's height.
        if (columnHeight != m_columnHeight) {
            changed = true;
            for (Row &row : m_rows)
                row.stale = row.stale || row.figures;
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
        m_arrived = false;
    }
    // (The header, footer or page range changed: the same pages.)
    if (!changed && size == m_size && (m_complete || m_flow))
        return;
    m_size = size;
    m_columnWidth = width;
    m_columnHeight = columnHeight;
    m_scale = scale;
    *m_context = ctx;
    m_laidOut = m_options;
    m_renderedWidth = width;

    // The pages, one screen of read mode's columns after another.
    m_pages.clear();
    m_spots.clear();
    m_flow = std::make_unique<md::ReadFlow>(m_source.get());
    m_flow->setKeptLines(0);
    md::Geometry geometry;
    geometry.columns = columns;
    geometry.height = columnHeight;
    geometry.width = qFloor(width * scale);
    geometry.gap = qRound(columnGap * scale);
    m_flow->setGeometry(geometry);
    m_next = md::Position();
    m_complete = false;
}

bool MarkdownSource::paginateMore(int milliseconds)
{
    if (m_complete || !m_flow)
        return true;
    QElapsedTimer timer;
    timer.start();
    const int rows = int(m_rows.size());
    while (m_next.row < rows || m_next.floatRow >= 0) {
        md::Screen screen = m_flow->fill(m_next);
        if (screen.empty())
            break;
        const int page = int(m_pages.size());
        const size_t before = m_spots.size();
        for (const md::Column &column : screen.columns) {
            for (const md::Segment &s : column.segments) {
                if (s.part == md::Segment::Part::Row && !m_rows[size_t(s.row)].gap)
                    m_spots.push_back({s.row, s.yFrom, page});
            }
        }
        // In document order (pictures that moved come after what follows
        // them): this page's, then merged with the pages before.
        const auto order = [](const Spot &a, const Spot &b) { return std::pair(a.row, a.y) < std::pair(b.row, b.y); };
        const auto middle = m_spots.begin() + qsizetype(before);
        std::stable_sort(middle, m_spots.end(), order);
        std::inplace_merge(m_spots.begin(), middle, m_spots.end(), order);
        m_pages.push_back({std::move(screen.columns)});
        if (screen.atEnd || !(m_next < screen.end))
            break;
        m_next = screen.end;
        if (milliseconds >= 0 && timer.elapsed() >= milliseconds)
            return false;
    }
    finish();
    return true;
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
        if (spot.row == last || !row.rendered || row.kind == md::RowKind::Gap)
            continue;
        last = spot.row;
        result.append(row.rendered->renderedText());
    }
    return result;
}

int MarkdownSource::pageCount() const
{
    return qMax(1, int(m_pages.size()));
}

void MarkdownSource::paintPage(QPainter &painter, int index) const
{
    if (index < 0 || index >= int(m_pages.size()))
        return;
    const theme::PaperColors paper;
    const Page &page = m_pages[size_t(index)];
    const qreal width = qFloor(m_columnWidth * m_scale);
    const qreal room = m_options.numberEquations ? equationRoom() : 0;
    const auto paintRow = [&](const Row &row, qreal top) {
        const RenderedBlock &b = *row.rendered;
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
            painter.drawText(QRectF(width - room, top + b.stripHeight(), room, b.height() - b.stripHeight()),
                             Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("(%1)").arg(row.equation));
            painter.restore();
        } else {
            b.paint(painter, QPointF(0, top), width);
        }
    };
    for (int c = 0; c < int(page.columns.size()); ++c) {
        painter.save();
        painter.translate(c * (m_columnWidth + columnGap), 0);
        painter.scale(1 / m_scale, 1 / m_scale);
        qreal y = 0;
        for (const md::Segment &s : page.columns[size_t(c)].segments) {
            if (s.part != md::Segment::Part::Row)
                continue;
            const Row &row = m_rows[size_t(s.row)];
            if (!row.rendered) {
                y += s.yTo - s.yFrom;
                continue;
            }
            // Only the column: a line or border on its edge is kept whole.
            if (s.repeatHeader) {
                // The table's header row, again over the part that goes on here.
                painter.save();
                painter.setClipRect(QRectF(-2, y, width + 4, row.headerHeight), Qt::IntersectClip);
                paintRow(row, y - row.headerTop);
                painter.restore();
                y += row.headerHeight;
            }
            const qreal h = s.yTo - s.yFrom;
            if (h <= 0)
                continue;
            painter.save();
            painter.setClipRect(QRectF(-2, y, width + 4, h), Qt::IntersectClip);
            paintRow(row, y - s.yFrom);
            painter.restore();
            if (s.yTo < row.height && row.kind == md::RowKind::Table) {
                // A table cut here: its line closes the part.
                const RenderedBlock &b = *row.rendered;
                const RenderedBlock::TableGrid *grid = b.tableGrid();
                if (grid && b.breaks().lineColor.isValid()) {
                    const qreal from = grid->xs.front() * row.scale;
                    const qreal to = qMin<qreal>(width, grid->xs.back() * row.scale);
                    if (to > from)
                        painter.fillRect(QRectF(from, y + h - 1, to - from, 1), b.breaks().lineColor);
                }
            }
            y += h;
        }
        painter.restore();
    }
}

int MarkdownSource::pageAt(int position) const
{
    if (m_spots.empty())
        return 0;
    const auto it = std::upper_bound(m_lineStarts.cbegin(), m_lineStarts.cend(), position);
    const int line = qBound(0, int(it - m_lineStarts.cbegin()) - 1, int(m_lineStarts.size()) - 1);
    const int row = m_source->rowForLine(line);
    int y = 0;
    if (row < int(m_rows.size()) && m_rows[size_t(row)].firstLine <= line) {
        const Row &r = m_rows[size_t(row)];
        y = m_source->yOfLine(row, line);
        // Text and code: the laid-out line holding the character, as the
        // Visual view places a caret there (VisualView's paintCarets).
        const RenderedBlock *b = r.rendered.get();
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

QList<MarkdownSource::Placed> MarkdownSource::pageContents(int index) const
{
    QList<Placed> result;
    if (index < 0 || index >= int(m_pages.size()))
        return result;
    const Page &page = m_pages[size_t(index)];
    for (int c = 0; c < int(page.columns.size()); ++c) {
        qreal y = 0;
        for (const md::Segment &s : page.columns[size_t(c)].segments) {
            if (s.part != md::Segment::Part::Row)
                continue;
            const Row &row = m_rows[size_t(s.row)];
            const qreal header = s.repeatHeader ? row.headerHeight : 0;
            if (!row.gap) {
                Placed placed;
                placed.column = c;
                placed.firstLine = row.firstLine;
                placed.lastLine = row.lastLine;
                placed.kind = row.kind;
                placed.whole = s.yFrom == 0 && s.yTo >= row.height;
                placed.repeatHeader = s.repeatHeader;
                placed.top = y / m_scale;
                placed.height = (s.yTo - s.yFrom + header) / m_scale;
                result.append(placed);
            }
            y += s.yTo - s.yFrom + header;
        }
    }
    return result;
}

} // namespace vn::print
