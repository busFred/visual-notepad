#include "print/PrintLayout.h"

#include "Theme.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QHash>
#include <QImage>
#include <QPageRanges>
#include <QPagedPaintDevice>
#include <QPainter>
#include <QPicture>
#include <QPrinter>
#include <QPrinterInfo>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTextLayout>

#include <algorithm>
#include <cmath>

namespace vn::print {

namespace {

// Text is drawn with fonts sized in pixels, in a painter scaled to
// twentieths of a point ("twips"): a pixel size does not depend on the
// device's resolution (a point size would be re-resolved by QPainter for
// each device), and at 20 units per point the whole-pixel sizes still give
// every half point. Hinting is off so advances are the font's own, not
// rounded for one resolution.
constexpr qreal twips = 20;

QString tr(const char *text)
{
    return QCoreApplication::translate("Print", text);
}

QFont sized(QFont font, qreal points)
{
    font.setPixelSize(qMax(1, qRound(points * twips)));
    font.setHintingPreference(QFont::PreferNoHinting);
    return font;
}

// Paper colours: the page is printed in black on white whatever the theme.
const QColor textColor(0x1f, 0x1f, 0x1f);
const QColor lineNumberColor(0x99, 0x99, 0x99);
const QColor headerColor(0x5f, 0x5f, 0x5f);
const QColor ruleColor(0xd0, 0xd0, 0xd0);
constexpr qreal ruleGap = 8;    // Rule above the content, points
constexpr qreal headerGap = 3;  // Header text above the rule
constexpr qreal footerGap = 10; // Footer text below the content

QString expandTabs(const QString &line, int tabSize)
{
    if (!line.contains(u'\t'))
        return line;
    tabSize = qMax(1, tabSize);
    QString result;
    result.reserve(line.size() + 4 * tabSize);
    for (const QChar c : line) {
        if (c == u'\t')
            result.append(QString(tabSize - result.size() % tabSize, u' '));
        else
            result.append(c);
    }
    return result;
}

// Most characters measured or laid out at once. Qt keeps widths in 26.6
// fixed point, which a line of some 150 000 characters overflows (it was
// then taken to fit), and lays a long line without spaces out in time
// that grows faster than its length.
constexpr qsizetype layoutPart = 4096;

bool isPlainAscii(const QString &s)
{
    for (const QChar c : s) {
        if (c.unicode() < 0x20 || c.unicode() > 0x7e)
            return false;
    }
    return true;
}

} // namespace

QString headerId(Header header)
{
    switch (header) {
    case Header::None: return QStringLiteral("none");
    case Header::FileName: return QStringLiteral("fileName");
    case Header::FileNameAndDate: return QStringLiteral("fileNameAndDate");
    case Header::FilePath: return QStringLiteral("filePath");
    case Header::Date: return QStringLiteral("date");
    case Header::DocumentTitle: return QStringLiteral("documentTitle");
    }
    return {};
}

Header headerFromId(const QString &id)
{
    for (Header h : {Header::None, Header::FileName, Header::FileNameAndDate, Header::FilePath, Header::Date,
                     Header::DocumentTitle}) {
        if (headerId(h) == id)
            return h;
    }
    return Header::FileNameAndDate;
}

QString footerId(Footer footer)
{
    switch (footer) {
    case Footer::None: return QStringLiteral("none");
    case Footer::PageNumber: return QStringLiteral("pageNumber");
    case Footer::PageOfTotal: return QStringLiteral("pageOfTotal");
    case Footer::FileNameAndPage: return QStringLiteral("fileNameAndPage");
    }
    return {};
}

Footer footerFromId(const QString &id)
{
    for (Footer f : {Footer::None, Footer::PageNumber, Footer::PageOfTotal, Footer::FileNameAndPage}) {
        if (footerId(f) == id)
            return f;
    }
    return Footer::PageOfTotal;
}

QString marginsId(Margins margins)
{
    switch (margins) {
    case Margins::Normal: return QStringLiteral("normal");
    case Margins::Narrow: return QStringLiteral("narrow");
    case Margins::Wide: return QStringLiteral("wide");
    }
    return {};
}

Margins marginsFromId(const QString &id)
{
    for (Margins m : {Margins::Normal, Margins::Narrow, Margins::Wide}) {
        if (marginsId(m) == id)
            return m;
    }
    return Margins::Normal;
}

// PageSetup -----------------------------------------------------------------

QSizeF PageSetup::paperSize() const
{
    const QSizeF size = paper.size(QPageSize::Point);
    return orientation == QPageLayout::Landscape ? size.transposed() : size;
}

QMarginsF PageSetup::margin() const
{
    QMarginsF chosen(72, 72, 72, 72);
    switch (margins) {
    case Margins::Narrow: chosen = {36, 36, 36, 36}; break;
    case Margins::Wide: chosen = {144, 72, 144, 72}; break;
    case Margins::Normal: break;
    }
    // On paper too small for them (A7 and smaller with wide margins; a
    // settings file or a printer may name any paper), the margins across
    // and down take at most 3/4 of it, in the same proportion: the text
    // keeps a quarter of the paper, never nothing or less.
    const QSizeF paper = paperSize();
    constexpr qreal most = 0.75;
    if (const qreal across = chosen.left() + chosen.right(); across > paper.width() * most) {
        const qreal scale = paper.width() * most / across;
        chosen.setLeft(chosen.left() * scale);
        chosen.setRight(chosen.right() * scale);
    }
    if (const qreal down = chosen.top() + chosen.bottom(); down > paper.height() * most) {
        const qreal scale = paper.height() * most / down;
        chosen.setTop(chosen.top() * scale);
        chosen.setBottom(chosen.bottom() * scale);
    }
    return chosen;
}

QRectF PageSetup::contentRect() const
{
    return QRectF(QPointF(0, 0), paperSize()).marginsRemoved(margin());
}

HeaderText headerText(Header header, const DocumentInfo &info)
{
    const QString date = info.date.isValid() ? info.date.toString(Qt::ISODate) : QString();
    const QString path = info.path.isEmpty() ? info.name : QDir::toNativeSeparators(info.path);
    switch (header) {
    case Header::None: return {};
    case Header::FileName: return {info.name, {}};
    case Header::FileNameAndDate: return {info.name, date};
    case Header::FilePath: return {path, {}};
    case Header::Date: return {{}, date};
    case Header::DocumentTitle: return {info.title.isEmpty() ? info.name : info.title, {}};
    }
    return {};
}

QString footerText(Footer footer, const DocumentInfo &info, int page, int pageCount)
{
    switch (footer) {
    case Footer::None: return {};
    // (One arg() for all: a name with "%1" or "%2" in it stays as it is.)
    case Footer::PageNumber: return tr("Page %1").arg(page);
    case Footer::PageOfTotal:
        return tr("Page %1 of %2").arg(QString::number(page),
                                       pageCount > 0 ? QString::number(pageCount) : QStringLiteral("…"));
    case Footer::FileNameAndPage: return tr("%1 · Page %2").arg(info.name, QString::number(page));
    }
    return {};
}

// PlainTextSource -------------------------------------------------------------

PlainTextSource::PlainTextSource(const QString &text, const Options &options)
    : m_options(options)
{
    qsizetype start = 0;
    while (true) {
        const qsizetype end = text.indexOf(u'\n', start);
        QString line = text.mid(start, (end < 0 ? text.size() : end) - start);
        if (line.endsWith(u'\r'))
            line.chop(1);
        m_lineStarts.append(int(start));
        m_raw.append(std::move(line));
        if (end < 0)
            break;
        start = end + 1;
    }
    // The empty line after a final line break is not printed.
    if (m_raw.size() > 1 && m_raw.constLast().isEmpty()) {
        m_raw.removeLast();
        m_lineStarts.removeLast();
    }
}

QFont PlainTextSource::layoutFont() const
{
    return sized(m_options.font, m_options.pointSize);
}

qreal PlainTextSource::textLeft() const
{
    return m_gutter / twips;
}

qreal PlainTextSource::textWidth() const
{
    return m_textWidthTw / twips;
}

void PlainTextSource::paginate(const QSizeF &size)
{
    if (size == m_size && m_options == m_laidOut && !m_visual.isEmpty())
        return;
    m_size = size;
    m_laidOut = m_options;
    const QFont font = layoutFont();
    const QFontMetricsF metrics(font);
    m_lineHeight = metrics.lineSpacing();
    m_ascent = metrics.ascent();

    // A monospaced font measures ASCII lines without shaping them.
    const qreal advance = metrics.horizontalAdvance(u'0');
    m_charAdvance = advance;
    for (const QChar c : QStringLiteral(" iWm._@")) {
        if (std::abs(metrics.horizontalAdvance(c) - advance) > 0.01) {
            m_charAdvance = 0;
            break;
        }
    }

    m_gutter = 0;
    if (m_options.lineNumbers) {
        const int last = m_options.firstLineNumber + int(m_raw.size()) - 1;
        m_gutter = metrics.horizontalAdvance(QString::number(qMax(1, last))) + 2 * advance;
    }
    m_textWidthTw = qMax(advance, size.width() * twips - m_gutter);
    m_linesPerPage = qMax(1, int(std::floor(size.height() * twips / m_lineHeight + 1e-6)));

    if (m_expandedTabSize != m_options.tabSize) {
        m_lines.clear();
        m_lines.reserve(m_raw.size());
        for (const QString &line : std::as_const(m_raw))
            m_lines.append(expandTabs(line, m_options.tabSize)); // Shared when it has no tab
        m_expandedTabSize = m_options.tabSize;
    }

    ++m_layoutCount;
    m_measured = 0;
    m_longestMeasured = 0;
    const auto measuring = [this](qsizetype length) {
        m_measured += length;
        m_longestMeasured = qMax(m_longestMeasured, length);
    };
    m_visual.clear();
    m_visual.reserve(m_lines.size());
    m_firstVisual.resize(m_lines.size());
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    const qreal limit = m_textWidthTw + 0.01;
    // Characters from `from` on, at most a part's worth, not splitting a
    // surrogate pair.
    const auto part = [](const QString &line, qsizetype from) {
        qsizetype n = qMin(layoutPart, line.size() - from);
        if (from + n < line.size() && n > 1 && line.at(from + n - 1).isHighSurrogate())
            --n;
        return n;
    };
    for (int i = 0; i < m_lines.size(); ++i) {
        const QString &line = m_lines.at(i);
        m_firstVisual[i] = int(m_visual.size());
        const auto fits = [&] {
            if (m_charAdvance > 0 && isPlainAscii(line))
                return line.size() * m_charAdvance <= limit;
            // A part at a time, only as far as it takes to know.
            qreal width = 0;
            for (qsizetype from = 0; from < line.size() && width <= limit;) {
                const qsizetype n = part(line, from);
                measuring(n);
                width += metrics.horizontalAdvance(line.mid(from, n));
                from += n;
            }
            return width <= limit;
        };
        if (!m_options.wrap || line.isEmpty() || fits()) {
            m_visual.append({i, 0, int(line.size()), true});
            continue;
        }
        // Laid out a part at a time: all its lines but the last, which may
        // go on in the next part, laid out again from its start with it.
        bool first = true;
        for (qsizetype from = 0; from < line.size();) {
            const qsizetype n = part(line, from);
            const bool more = from + n < line.size();
            measuring(n);
            QTextLayout layout(line.mid(from, n), font);
            layout.setTextOption(option);
            layout.setCacheEnabled(false);
            layout.beginLayout();
            QList<std::pair<int, int>> lines; // Start and length in the part
            for (QTextLine textLine = layout.createLine(); textLine.isValid(); textLine = layout.createLine()) {
                textLine.setLineWidth(m_textWidthTw);
                lines.append({textLine.textStart(), textLine.textLength()});
            }
            layout.endLayout();
            if (lines.isEmpty())
                break;
            const qsizetype kept = more && lines.size() > 1 ? lines.size() - 1 : lines.size();
            for (qsizetype k = 0; k < kept; ++k) {
                m_visual.append({i, int(from) + lines.at(k).first, lines.at(k).second, first});
                first = false;
            }
            const qsizetype step = kept < lines.size() ? lines.at(kept).first : n;
            from += step > 0 ? step : n;
        }
        if (first)
            m_visual.append({i, 0, int(line.size()), true});
    }
}

int PlainTextSource::pageCount() const
{
    return qMax(1, int((m_visual.size() + m_linesPerPage - 1) / m_linesPerPage));
}

void PlainTextSource::paintPage(QPainter &painter, int index) const
{
    const int from = index * m_linesPerPage;
    const int to = qMin(int(m_visual.size()), from + m_linesPerPage);
    if (from >= to)
        return;
    painter.save();
    painter.scale(1 / twips, 1 / twips);
    const QFont font = layoutFont();
    painter.setFont(font);
    const QFontMetricsF metrics(font);
    const qreal numberRight = m_gutter - 2 * metrics.horizontalAdvance(u'0');

    if (m_options.lineNumbers) {
        painter.setPen(lineNumberColor);
        for (int k = from; k < to; ++k) {
            const VisualLine &v = m_visual.at(k);
            if (!v.first)
                continue;
            const QString number = QString::number(m_options.firstLineNumber + v.line);
            const qreal baseline = (k - from) * m_lineHeight + m_ascent;
            painter.drawText(QPointF(numberRight - metrics.horizontalAdvance(number), baseline), number);
        }
    }

    painter.setPen(textColor);
    // Lines that do not wrap stop at the margin.
    painter.setClipRect(QRectF(m_gutter, 0, m_textWidthTw, m_size.height() * twips), Qt::IntersectClip);
    // Characters past the margin are not drawn at all (a minified file has
    // lines of megabytes): even at a quarter of a digit's width each, no
    // more than this many can show.
    const int maxShown = int(m_textWidthTw / qMax(1.0, metrics.horizontalAdvance(u'0') / 4)) + 16;
    for (int k = from; k < to; ++k) {
        const VisualLine &v = m_visual.at(k);
        const qreal baseline = (k - from) * m_lineHeight + m_ascent;
        painter.drawText(QPointF(m_gutter, baseline),
                         m_lines.at(v.line).mid(v.start, qMin(v.length, maxShown)));
    }
    painter.restore();
}

int PlainTextSource::pageAt(int position) const
{
    if (m_visual.isEmpty())
        return 0;
    const auto it = std::upper_bound(m_lineStarts.cbegin(), m_lineStarts.cend(), position);
    const int line = qBound(0, int(it - m_lineStarts.cbegin()) - 1, int(m_lines.size()) - 1);
    // Its column as printed: a tab is the spaces it expanded to.
    const QString &raw = m_raw.at(line);
    const int column = qBound(0, position - m_lineStarts.at(line), int(raw.size()));
    int printed = column;
    if (raw.left(column).contains(u'\t')) {
        const int tabSize = qMax(1, m_expandedTabSize);
        printed = 0;
        for (int i = 0; i < column; ++i)
            printed += raw.at(i) == u'\t' ? tabSize - printed % tabSize : 1;
    }
    // The last of the line's visual lines that starts at or before it.
    const auto first = m_visual.cbegin() + m_firstVisual.value(line);
    const auto end = line + 1 < m_firstVisual.size() ? m_visual.cbegin() + m_firstVisual.at(line + 1) : m_visual.cend();
    const auto after = std::upper_bound(first + 1, end, printed,
                                        [](int column, const VisualLine &v) { return column < v.start; });
    const int visual = int(after - m_visual.cbegin()) - 1;
    return qMin(pageCount() - 1, visual / m_linesPerPage);
}

QStringList PlainTextSource::pageText(int index) const
{
    QStringList result;
    const int from = index * m_linesPerPage;
    for (int k = from; k < qMin(int(m_visual.size()), from + m_linesPerPage); ++k) {
        const VisualLine &v = m_visual.at(k);
        result.append(m_lines.at(v.line).mid(v.start, v.length));
    }
    return result;
}

QList<int> PlainTextSource::pageLineNumbers(int index) const
{
    QList<int> result;
    const int from = index * m_linesPerPage;
    for (int k = from; k < qMin(int(m_visual.size()), from + m_linesPerPage); ++k) {
        const VisualLine &v = m_visual.at(k);
        result.append(v.first ? m_options.firstLineNumber + v.line : 0);
    }
    return result;
}

// Pages -------------------------------------------------------------------------

QSizeF pagePaper(const PageSetup &setup, const PageSource &source, int index)
{
    const QSizeF paper = setup.paperSize();
    return source.sidewaysMargins(index) ? paper.transposed() : paper;
}

void paintPage(QPainter &painter, const PageSetup &setup, const DocumentInfo &info, const PageSource &source,
               int index)
{
    // A page turned sideways has the paper turned, and margins of its own.
    const std::optional<QMarginsF> sideways = source.sidewaysMargins(index);
    const QRectF content = sideways ? QRectF(QPointF(0, 0), setup.paperSize().transposed()).marginsRemoved(*sideways)
                                    : setup.contentRect();
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    // Header and footer, in twips like the text (see `twips`).
    DocumentInfo shown = info;
    if (shown.title.isEmpty())
        shown.title = source.documentTitle();
    const HeaderText header = headerText(setup.header, shown);
    // (The count is not known until all pages are laid out.)
    const QString footer = footerText(setup.footer, info, index + 1, source.isComplete() ? source.pageCount() : 0);
    if (!header.left.isEmpty() || !header.right.isEmpty() || !footer.isEmpty()) {
        painter.save();
        painter.scale(1 / twips, 1 / twips);
        // (In the bundled text font, not the system's UI font, so that pages
        // print the same on every system.)
        const QFont font = sized(theme::defaultTextFont(), qBound<qreal>(4, setup.headerPoints, 36));
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const qreal left = content.left() * twips;
        const qreal width = content.width() * twips;
        if (!header.left.isEmpty() || !header.right.isEmpty()) {
            const qreal rule = (content.top() - ruleGap) * twips;
            const qreal baseline = rule - headerGap * twips - metrics.descent();
            painter.setPen(headerColor);
            const qreal rightWidth = metrics.horizontalAdvance(header.right);
            if (!header.right.isEmpty())
                painter.drawText(QPointF(left + width - rightWidth, baseline), header.right);
            if (!header.left.isEmpty()) {
                const qreal room = width - (header.right.isEmpty() ? 0 : rightWidth + 2 * metrics.height());
                painter.drawText(QPointF(left, baseline), metrics.elidedText(header.left, Qt::ElideMiddle, room));
            }
            painter.setPen(QPen(ruleColor, 0.5 * twips));
            painter.drawLine(QPointF(left, rule), QPointF(left + width, rule));
        }
        if (!footer.isEmpty()) {
            const QString shown = metrics.elidedText(footer, Qt::ElideMiddle, width);
            const qreal baseline = (content.bottom() + footerGap) * twips + metrics.ascent();
            painter.setPen(headerColor);
            painter.drawText(QPointF(left + (width - metrics.horizontalAdvance(shown)) / 2, baseline), shown);
        }
        painter.restore();
    }

    painter.translate(content.topLeft());
    const QMarginsF over = sideways ? QMarginsF() : source.overhang();
    painter.setClipRect(QRectF(QPointF(-over.left(), 0), content.size() + QSizeF(over.left() + over.right(), 0)),
                        Qt::IntersectClip);
    source.paintPage(painter, index);
    painter.restore();
}

// Most pixels a page is drawn in (64 MiB): what is larger, at a high zoom
// on a dense screen or on large paper, is drawn once, not twice as large;
// and beyond it smaller (the preview shows it scaled up).
constexpr qint64 maxRasterPixels = 16 * 1024 * 1024;

PageRaster pageRaster(const QSizeF &paper, int width)
{
    const qreal aspect = paper.height() / paper.width();
    const auto height = [&](qint64 w) { return qMax<qint64>(1, qRound64(aspect * w)); };
    qint64 w = qMax(1, width);
    if (w * height(w) > maxRasterPixels) {
        w = qMax<qint64>(1, qint64(std::sqrt(maxRasterPixels / aspect)));
        while (w > 1 && w * height(w) > maxRasterPixels)
            --w;
    }
    const QSize size(int(w), int(height(w)));
    return {size, qint64(size.width()) * size.height() * 4 <= maxRasterPixels ? 2 : 1};
}

QImage renderPage(const PageSetup &setup, const DocumentInfo &info, const PageSource &source, int index, int width)
{
    const QSizeF paper = pagePaper(setup, source, index);
    const auto [size, over] = pageRaster(paper, width);
    // Drawn twice as large, then averaged down (but see pageRaster): a
    // picture made for print (or a photo) shown several times smaller keeps
    // its fine lines as an even grey instead of losing some (smooth drawing
    // alone samples only a few pixels of what it shrinks by more than half).
    QImage image(size * over, QImage::Format_RGB32);
    image.fill(Qt::white);
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.scale(qreal(image.width()) / paper.width(), qreal(image.width()) / paper.width());
        paintPage(painter, setup, info, source, index);
    }
    return over == 1 ? image : image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

namespace {

// Paints page `index` with the painter in points from the page's corner;
// false if it cannot (printing stops).
using PagePainter = std::function<bool(QPainter &, int)>;

bool paintPages(QPagedPaintDevice &device, QPrinter *printer, const PageSetup &setup, const PageSource &source,
                const QList<int> &pages, bool turnPages, const std::function<bool(int)> &ready, const PagePainter &paint);

// Pages drawn ahead, each into a file of its own (a QPicture, recorded at
// the resolution it is replayed at, so that it replays as painted: clips are
// kept to its units), in a folder removed with it.
QString stagingDirectory; // For tests: drawn ahead there (empty: a folder of their own)

class StagedPages
{
public:
    StagedPages(qreal dpiX, qreal dpiY)
        : m_dpiX(dpiX)
        , m_dpiY(dpiY)
    {
    }
    ~StagedPages()
    {
        // (A folder of their own goes with its files; a test's stays.)
        if (!stagingDirectory.isEmpty()) {
            for (const QString &file : std::as_const(m_files))
                QFile::remove(file);
        }
    }
    StagedPages(const StagedPages &) = delete;
    StagedPages &operator=(const StagedPages &) = delete;
    bool isValid() const { return (!stagingDirectory.isEmpty() || m_dir.isValid()) && m_dpiX > 0 && m_dpiY > 0; }
    QString directory() const { return stagingDirectory.isEmpty() ? m_dir.path() : stagingDirectory; }
    bool stage(const PageSetup &setup, const DocumentInfo &info, const PageSource &source, int index)
    {
        QPicture picture;
        QPainter painter(&picture);
        painter.scale(m_dpiX / 72, m_dpiY / 72);
        paintPage(painter, setup, info, source, index);
        painter.end();
        // Written whole or not at all (QPicture::save says it saved what a
        // full disk did not take).
        const QString name = fileOf(index);
        m_files.append(name);
        const qint64 size = picture.size();
        QFile file(name);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        bool written = file.write(picture.data(), size) == size && file.flush();
        file.close();
        written = written && file.error() == QFileDevice::NoError && QFileInfo(name).size() == size;
        if (written)
            m_sizes.insert(index, size);
        return written;
    }
    bool has(int index) const { return m_sizes.contains(index); }
    // Painted where paintPage would paint it: the painter as for that.
    bool replay(QPainter &painter, int index) const
    {
        // (What was written, no more: read as it is, not as the picture's
        // own reading would, to its end.)
        const qint64 size = m_sizes.value(index, -1);
        QFile file(fileOf(index));
        if (size <= 0 || !file.open(QIODevice::ReadOnly))
            return false;
        const QByteArray data = file.read(size);
        if (data.size() != size)
            return false;
        QPicture picture;
        picture.setData(data.constData(), uint(size));
        if (picture.isNull())
            return false;
        // (QPicture::play scales by the device's resolution over its own.)
        const qreal deviceX = painter.device()->logicalDpiX();
        const qreal deviceY = painter.device()->logicalDpiY();
        painter.save();
        painter.scale(72 * picture.logicalDpiX() / (m_dpiX * deviceX), 72 * picture.logicalDpiY() / (m_dpiY * deviceY));
        painter.drawPicture(0, 0, picture);
        painter.restore();
        return true;
    }
    qint64 bytes() const
    {
        qint64 total = 0;
        for (const QString &file : std::as_const(m_files))
            total += QFileInfo(file).size();
        return total;
    }

private:
    QString fileOf(int index) const
    {
        const QDir dir(stagingDirectory.isEmpty() ? m_dir.path() : stagingDirectory);
        return dir.filePath(QString::number(index) + QStringLiteral(".page"));
    }
    QTemporaryDir m_dir;
    QStringList m_files;
    QHash<int, qint64> m_sizes; // Of the pages written, by index
    qreal m_dpiX;
    qreal m_dpiY;
};

qint64 lastStagedBytes = 0;
QString lastStagingDirectory;

} // namespace

bool printPages(QPrinter &printer, const PageSetup &setup, const DocumentInfo &info, const PageSource &source,
                const QList<int> &pages, const std::function<bool(int)> &ready)
{
    // Our own margins: the coordinates start at the paper's corner.
    printer.setFullPage(true);
    // A PDF turns its sideways pages; paper is drawn on turned (see paintPages).
    const bool turnPages = printer.outputFormat() == QPrinter::PdfFormat;
    const PagePainter direct = [&](QPainter &painter, int index) {
        paintPage(painter, setup, info, source, index);
        return true;
    };
    lastStagedBytes = 0;
    lastStagingDirectory.clear();
    // A job once begun is finished by ending it, its pages printed (Qt's PDF
    // and CUPS printers cannot abort one): every page that may wait is made
    // ready before the job begins, and then kept as it is (its diagrams'
    // blocks held: PageSource::keepPage) or, when there is no room for
    // that, drawn ahead into a file; only then is the job begun, the pages
    // drawn ahead printed from their files and the others painted straight
    // (drawing a page ahead costs much more: a picture in a file of drawing
    // is a PNG, encoded on this thread), waiting for nothing. Stopped
    // meanwhile, nothing is sent. (Each page drawn ahead is let go, as
    // painting lets it go: the pictures held stay within the limit.)
    QList<int> ahead;
    QSet<int> seen;
    for (const int index : pages) {
        if (index >= 0 && index < source.pageCount() && !seen.contains(index) && source.pageMayWait(index))
            ahead.append(index);
        seen.insert(index);
    }
    if (!ready || ahead.isEmpty())
        return paintPages(printer, &printer, setup, source, pages, turnPages, {}, direct);
    // The pages kept are let go when the job ends, however it ends, except
    // after `ready` stopped it: the source may be gone with the wait (its
    // window deleted), and the caller lets them go if it is not.
    bool sourceThere = true;
    const auto release = qScopeGuard([&source, &sourceThere] {
        if (sourceThere)
            source.releaseKeptPages();
    });
    StagedPages staged(printer.logicalDpiX(), printer.logicalDpiY());
    lastStagingDirectory = staged.directory();
    if (!staged.isValid())
        return false;
    for (const int index : std::as_const(ahead)) {
        if (!ready(index)) {
            sourceThere = false;
            return false;
        }
        if (!source.keepPage(index) && !staged.stage(setup, info, source, index))
            return false;
    }
    lastStagedBytes = staged.bytes();
    // (A page not read back as written stops the job, aborted where the
    // printer can do that.)
    return paintPages(printer, &printer, setup, source, pages, turnPages, {}, [&](QPainter &painter, int index) {
        return staged.has(index) ? staged.replay(painter, index) : direct(painter, index);
    });
}

qint64 printStagedBytes()
{
    return lastStagedBytes;
}

QString printLastStagingDirectory()
{
    return lastStagingDirectory;
}

void setPrintStagingDirectoryForTests(const QString &directory)
{
    stagingDirectory = directory;
}

bool printPages(QPagedPaintDevice &device, const PageSetup &setup, const DocumentInfo &info,
                const PageSource &source, const QList<int> &pages, const std::function<bool(int)> &ready)
{
    device.setPageMargins(QMarginsF(), QPageLayout::Point);
    return paintPages(device, nullptr, setup, source, pages, true, ready, [&](QPainter &painter, int index) {
        paintPage(painter, setup, info, source, index);
        return true;
    });
}

namespace {

// Pages turned sideways (PageSource::sidewaysMargins): with turnPages (a
// PDF), each such page is a page of the other orientation (Qt applies a page
// layout set just before newPage() to the new page: QPagedPaintDevice::
// setPageOrientation); on paper the page is drawn turned a quarter on the
// paper as it is, since how a printer takes pages that change orientation
// in the middle of a job is up to its driver.
bool paintPages(QPagedPaintDevice &device, QPrinter *printer, const PageSetup &setup, const PageSource &source,
                const QList<int> &pages, bool turnPages, const std::function<bool(int)> &ready, const PagePainter &paint)
{
    const QPageLayout::Orientation normal = setup.orientation;
    const QPageLayout::Orientation turned =
        normal == QPageLayout::Portrait ? QPageLayout::Landscape : QPageLayout::Portrait;
    QList<int> shown;
    for (const int index : pages) {
        if (index >= 0 && index < source.pageCount())
            shown.append(index);
    }
    const auto orientationOf = [&](int index) {
        return turnPages && source.sidewaysMargins(index) ? turned : normal;
    };
    if (!shown.isEmpty() && turnPages)
        device.setPageOrientation(orientationOf(shown.constFirst()));
    QPainter painter;
    if (!painter.begin(&device))
        return false;
    const qreal scale = device.logicalDpiX() / 72.0;
    bool first = true;
    for (const int index : std::as_const(shown)) {
        // (A page that waits is not painted while it does. Used only for a
        // file of our own: stopped, nothing of it is kept.)
        if (ready && !ready(index)) {
            painter.end();
            return false;
        }
        if (!first) {
            if (turnPages && device.pageLayout().orientation() != orientationOf(index))
                device.setPageOrientation(orientationOf(index));
            if (!device.newPage()) {
                painter.end();
                return false;
            }
        }
        first = false;
        painter.save();
        painter.scale(scale, scale);
        if (!turnPages && source.sidewaysMargins(index)) {
            // The turned page on the paper: its top along the paper's right edge.
            painter.translate(setup.paperSize().width(), 0);
            painter.rotate(90);
        }
        const bool painted = paint(painter, index);
        painter.restore();
        if (!painted) {
            if (printer)
                printer->abort();
            painter.end();
            return false;
        }
    }
    const bool done = painter.end();
    if (turnPages)
        device.setPageOrientation(normal);
    return done;
}

} // namespace

QList<int> printOrder(const QList<int> &pages, bool lastPageFirst, int copies, bool collate)
{
    QList<int> ordered = pages;
    if (lastPageFirst)
        std::reverse(ordered.begin(), ordered.end());
    copies = qMax(1, copies);
    QList<int> result;
    result.reserve(ordered.size() * copies);
    if (collate) {
        for (int copy = 0; copy < copies; ++copy)
            result.append(ordered);
    } else {
        for (const int page : std::as_const(ordered)) {
            for (int copy = 0; copy < copies; ++copy)
                result.append(page);
        }
    }
    return result;
}

QList<int> applyCupsPageChoices(const QList<int> &pages, QStringList *cupsOptions, bool parityFlipped)
{
    // Takes an option out, its value with it (key, value, key, value, ...).
    const auto take = [cupsOptions](const QString &key) {
        for (qsizetype i = 0; i + 1 < cupsOptions->size(); i += 2) {
            if (cupsOptions->at(i) == key) {
                const QString value = cupsOptions->at(i + 1);
                cupsOptions->remove(i, 2);
                return value;
            }
        }
        return QString();
    };
    const QString set = take(QStringLiteral("page-set"));
    const QString typed = take(QStringLiteral("page-ranges"));
    QList<int> result = pages;
    if (const QPageRanges ranges = QPageRanges::fromString(typed); !ranges.isEmpty())
        result.removeIf([&ranges](int page) { return !ranges.contains(page + 1); });
    if (set == QLatin1String("odd") || set == QLatin1String("even")) {
        const bool odd = (set == QLatin1String("odd")) != parityFlipped;
        result.removeIf([odd](int page) { return ((page + 1) % 2 == 1) != odd; });
    }
    return result;
}

QList<int> parsePageRanges(const QString &text, int pageCount, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return QList<int>();
    };
    const auto number = [](QString s, bool *ok) {
        s = s.trimmed();
        return s.toInt(ok);
    };
    QList<int> pages;
    const QStringList parts = text.split(u',');
    for (QString part : parts) {
        part.replace(QChar(0x2013), u'-'); // En dash
        part = part.trimmed();
        if (part.isEmpty())
            continue;
        const QString bad = tr("“%1” is not a page or a range of pages, such as 1-3, 5.").arg(part);
        int first = 0;
        int last = 0;
        bool ok = false;
        if (const qsizetype dash = part.indexOf(u'-'); dash >= 0) {
            first = number(part.left(dash), &ok);
            if (!ok)
                return fail(bad);
            const QString rest = part.mid(dash + 1).trimmed();
            if (rest.isEmpty()) {
                last = pageCount;
            } else {
                last = number(rest, &ok);
                if (!ok)
                    return fail(bad);
            }
        } else {
            first = last = number(part, &ok);
            if (!ok)
                return fail(bad);
        }
        if (first < 1 || last < 1 || first > pageCount || last > pageCount)
            return fail(pageCount == 1 ? tr("This document has 1 page.")
                                       : tr("This document has %1 pages.").arg(pageCount));
        if (first > last)
            return fail(tr("“%1” goes backwards: write the lower page first.").arg(part));
        for (int page = first; page <= last; ++page)
            pages.append(page - 1);
    }
    if (pages.isEmpty())
        return fail(tr("Type the pages to print, such as 1-3, 5."));
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    if (error)
        error->clear();
    return pages;
}

QPageSize paperForLocale(const QLocale &locale)
{
    // CLDR common/supplemental/supplementalData.xml: <paperSize type="US-Letter"
    // territories="BZ CA CL CO CR GT MX NI PA PH PR SV US VE"/>; A4 elsewhere.
    switch (locale.territory()) {
    case QLocale::Belize:
    case QLocale::Canada:
    case QLocale::Chile:
    case QLocale::Colombia:
    case QLocale::CostaRica:
    case QLocale::Guatemala:
    case QLocale::Mexico:
    case QLocale::Nicaragua:
    case QLocale::Panama:
    case QLocale::Philippines:
    case QLocale::PuertoRico:
    case QLocale::ElSalvador:
    case QLocale::UnitedStates:
    case QLocale::Venezuela:
        return QPageSize(QPageSize::Letter);
    default:
        return QPageSize(QPageSize::A4);
    }
}

QPageSize defaultPaper()
{
    const QPrinterInfo printer = QPrinterInfo::defaultPrinter();
    if (!printer.isNull()) {
        const QPageSize size = printer.defaultPageSize();
        if (size.isValid())
            return size;
    }
    return paperForLocale(QLocale::system());
}

} // namespace vn::print
