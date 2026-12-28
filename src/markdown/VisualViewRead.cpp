// Columns of the visual view (see VisualView::setReadMode). Which part of
// which row each column shows, and how the moves go, is md::ReadFlow's; here
// are the rows it reads, where the columns go, the painting, and the keys,
// wheel and buttons that move it.
//
// The view edits in columns as it does scrolling, unless it is locked. An
// edit, or a block opened as source, renumbers the rows: the screen is filled
// again from the same place in the text (ReadAnchor), so what is before the
// edit stands still, and what is after it moves over the column breaks. The
// caret going past the last column moves the view on as setCaretMove says.
#include "VisualView.h"

#include "../Settings.h"
#include "../Theme.h"
#include "../editor/ReadControls.h"
#include "DiagramDrawing.h"
#include "ImageViewer.h"
#include "MarkdownModel.h"

#include <QAbstractButton>
#include <QApplication>
#include <QFontMetricsF>
#include <QFrame>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScopedValueRollback>
#include <QScreen>
#include <QTextBlock>
#include <QTimer>
#include <QTouchEvent>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <utility>

namespace vn {

namespace {

// The room around the columns and the buttons are the source view's columns' too.
constexpr int readTop = columns::topRoom;
constexpr int readBottom = columns::bottomRoom;
constexpr int pageArrowSize = columns::pageArrowSize;
constexpr int pageArrowInset = columns::pageArrowInset;
constexpr int lineButtonSize = columns::lineButtonSize;
constexpr int lineButtonTop = columns::lineButtonTop;
constexpr int lineButtonBottom = columns::lineButtonBottom;
// Room a column's rows have outside it, as in the scrolling view: the
// chevron of a heading sits left of the text (VisualView.cpp's sideMargin).
constexpr qreal readMargin = 26;

using ReadButton = columns::PageButton;

constexpr int previewWidth = 320;
constexpr int previewHeight = 240;
constexpr int previewPadding = 6;
constexpr int glowRoom = 6;

bool isTouchMouse(const QMouseEvent *event)
{
    return event->pointingDevice()->type() == QInputDevice::DeviceType::TouchScreen
           || event->source() == Qt::MouseEventSynthesizedByQt
           || event->source() == Qt::MouseEventSynthesizedBySystem;
}

} // namespace

class VisualView::ReadChipPreview : public QFrame
{
public:
    explicit ReadChipPreview(QWidget *parent)
        : QFrame(parent, Qt::ToolTip | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus)
    {
        setObjectName(QStringLiteral("ReadChipPreview"));
        setAttribute(Qt::WA_StyledBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

    void showPictures(QList<QImage> pictures, const QRect &chip, const QRect &available)
    {
        m_pictures = std::move(pictures);
        m_boxes.clear();
        const int width = qMin(previewWidth, available.width()) - 2 * previewPadding;
        const int height = qMin(previewHeight, available.height()) - 2 * previewPadding;
        if (width <= 0 || height <= 0)
            return;
        const qreal gap = qMin<qreal>(4, qreal(width) / (4 * m_pictures.size()));
        const qreal slot = (width - gap * (m_pictures.size() - 1)) / m_pictures.size();
        qreal x = previewPadding;
        qreal tallest = 0;
        for (const QImage &image : std::as_const(m_pictures)) {
            QSizeF size = image.deviceIndependentSize();
            if (size.width() > slot || size.height() > height)
                size.scale(slot, height, Qt::KeepAspectRatio);
            m_boxes.append(QRectF(QPointF(x, 0), size));
            tallest = qMax(tallest, size.height());
            x += size.width() + gap;
        }
        for (QRectF &box : m_boxes)
            box.moveTop(previewPadding + (tallest - box.height()) / 2);
        const QSize size(qCeil(x - gap + previewPadding), qCeil(tallest + 2 * previewPadding));
        int left = chip.right() + previewPadding;
        int top = chip.top();
        if (left + size.width() > available.right() + 1) {
            left = chip.left() - previewPadding - size.width();
            if (left < available.left()) {
                left = chip.left();
                top = chip.bottom() + previewPadding;
                if (top + size.height() > available.bottom() + 1)
                    top = chip.top() - previewPadding - size.height();
            }
        }
        left = qBound(available.left(), left, available.right() + 1 - size.width());
        top = qBound(available.top(), top, available.bottom() + 1 - size.height());
        setGeometry(QRect(QPoint(left, top), size));
        show();
        update();
    }

    void clearPictures()
    {
        hide();
        m_pictures.clear();
        m_boxes.clear();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QFrame::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for (qsizetype i = 0; i < m_boxes.size(); ++i)
            painter.drawImage(m_boxes[i], m_pictures[i]);
    }

private:
    QList<QImage> m_pictures;
    QList<QRectF> m_boxes;
};

// ---------------------------------------------------------------------------
// The rows as the flow reads them

class VisualView::ReadRows : public md::RowSource
{
public:
    explicit ReadRows(VisualView *view)
        : m_view(view)
    {
    }

    int count() override { return int(m_view->m_rows.size()); }

    int height(int row) override
    {
        const Row r = m_view->m_rows[row].row;
        return r.rendered ? qCeil(m_view->renderedRowHeight(r, m_view->textWidth()))
                          : m_view->sourceLineCount(r.firstLine) * m_view->lineHeight();
    }

    int firstLine(int row) override { return m_view->m_rows[row].row.firstLine; }
    int lastLine(int row) override { return m_view->m_rows[row].row.lastLine; }
    int rowForLine(int line) override
    {
        return m_view->rowOfLine(qBound(0, line, m_view->document()->blockCount() - 1));
    }

    md::RowKind kind(int row) override
    {
        const RowInfo &info = m_view->m_rows[row];
        // (A line of a block open as source, or a blank line the caret is on.)
        if (!info.row.rendered)
            return md::RowKind::Normal;
        if (info.span < 0)
            return md::RowKind::Gap;
        if (info.chip)
            return md::RowKind::Unbreakable;
        const RenderedBlock *b = block(row);
        if (!b)
            return md::RowKind::Normal;
        if (b->kind() == RenderedBlock::Kind::Chip)
            return md::RowKind::Unbreakable;
        if (b->breaks().table)
            return md::RowKind::Table;
        if (m_view->itemOfRow(row))
            return b->kind() == RenderedBlock::Kind::Image ? md::RowKind::Unbreakable : md::RowKind::Normal;
        // Pictures that stand together move on as one does, if a column holds
        // them (with a note over and under them); more break between rows.
        if (b->isPictureGroup())
            return height(row) + 2 * noteHeight() <= m_view->readLayout().height ? md::RowKind::Picture : md::RowKind::Normal;
        const MarkdownModel::Span &span = m_view->m_model->spans()[info.span];
        const int blockIndex = span.block >= 0 ? span.block : span.previous;
        if (blockIndex < 0)
            return b->kind() == RenderedBlock::Kind::Image ? md::RowKind::Unbreakable : md::RowKind::Normal;
        const FoldKind fold = m_view->blockClass(blockIndex).kind;
        // Pictures and diagrams move to the next column if they must (not
        // equations, which stay with their text).
        if (fold == FoldKind::Figure && b->firstPicture())
            return md::RowKind::Picture;
        if (b->kind() == RenderedBlock::Kind::Image)
            return md::RowKind::Unbreakable;
        switch (fold) {
        case FoldKind::Heading:
            return md::RowKind::Heading;
        case FoldKind::Details:
            // A summary stays with what is under it.
            return !info.closed && m_view->isSummaryRow(row) && m_view->m_model->parsedBlock(blockIndex).rest.empty()
                       ? md::RowKind::Heading
                       : md::RowKind::Normal;
        case FoldKind::Table: // (One without a grid: merged cells.)
        case FoldKind::Figure:
        case FoldKind::Equation:
            return md::RowKind::Unbreakable;
        default:
            return md::RowKind::Normal;
        }
    }

    QList<int> cuts(int row) override
    {
        // (Source breaks between any two lines, as code in columns does.)
        if (!m_view->m_rows[row].row.rendered)
            return lineTops(row).mid(1);
        const RenderedBlock *b = block(row);
        return b ? b->breaks().cuts : QList<int>();
    }

    // The space above a block's first line (a box's padding)
    // goes with that line: a nudge does not stop on it, and the header of a
    // table is its first line (repeated only over the parts after it).
    QList<int> lineTops(int row) override
    {
        if (const Row r = m_view->m_rows[row].row; !r.rendered) {
            const int lines = m_view->sourceLineCount(r.firstLine);
            QList<int> tops(lines);
            for (int i = 0; i < lines; ++i)
                tops[i] = i * m_view->lineHeight();
            return tops;
        }
        const RenderedBlock *b = block(row);
        if (!b || b->breaks().lineTops.isEmpty())
            return {0};
        QList<int> tops = b->breaks().lineTops;
        tops.front() = 0;
        return tops;
    }

    // A table's parts may be one row (or a few lines of a tall one): the
    // header repeated over each part says what it is.
    int minPieceLines(int row) override
    {
        if (!m_view->m_rows[row].row.rendered || kind(row) == md::RowKind::Table)
            return 1;
        // (A row of pictures is as good as many lines.)
        const RenderedBlock *b = block(row);
        return b && b->isPictureGroup() ? 1 : 2;
    }

    int lineStep(int row) override { return m_view->m_rows[row].row.rendered ? 0 : m_view->lineHeight(); }

    // A chip as a collapsed block's, and a line of small text.
    int chipHeight() override
    {
        const RenderContext &ctx = m_view->renderContext();
        return qCeil(RenderedBlock::createChip({QStringLiteral("Image"), {}}, ctx)->height());
    }
    int noteHeight() override { return qCeil(QFontMetricsF(m_view->readNoteFont()).height()) + 4; }

    int headerHeight(int row) override
    {
        const RenderedBlock *b = block(row);
        return b && b->breaks().table ? b->breaks().headerHeight : 0;
    }

    // Lines through the rows' anchors (table rows, list items, code lines),
    // as the scrolling view places them. A visual line that has the start of
    // a source line shows that line (a table row's top is its border, a
    // little above where its line starts); else the line it goes on with.
    int sourceLineAt(int row, int y) override
    {
        const Row r = m_view->m_rows[row].row;
        const QList<int> tops = lineTops(row);
        const auto next = std::upper_bound(tops.begin(), tops.end(), y);
        const int end = next != tops.end() ? *next : qMax(y + 1, height(row));
        const qreal from = m_view->linePositionAt(row, y) + 1e-6;
        const qreal to = m_view->linePositionAt(row, end - 1) + 1e-6;
        const int line = std::floor(to) > std::floor(from) ? int(std::ceil(from - 2e-6)) : int(std::floor(from));
        return qBound(r.firstLine, line, r.lastLine);
    }

    int yOfLine(int row, int line) override
    {
        const auto [index, y] = m_view->placeOfLinePosition(line);
        if (index != row)
            return 0;
        // The top of the visual line that has the line's start.
        const QList<int> tops = lineTops(row);
        int top = 0;
        for (const int t : tops) {
            if (t > y + 0.5)
                break;
            top = t;
        }
        return top;
    }

private:
    const RenderedBlock *block(int row)
    {
        const RowInfo &info = m_view->m_rows[row];
        if (!info.row.rendered || info.span < 0)
            return nullptr;
        return m_view->renderedForRow(info.row);
    }

    VisualView *m_view;
};

// ---------------------------------------------------------------------------
// Mode and layout

void VisualView::setReadMode(bool on, int startLine)
{
    if (m_readMode == on)
        return;
    const bool wasActive = readActive();
    // The place, as a line position, at the width it was found at.
    const qreal position = wasActive ? m_readLinePosition : startLine >= 0 ? startLine : topLinePosition();
    invalidateReadChips();
    m_readMode = on;
    updateScrollMargins(); // (Read mode has its own columns.)
    m_readWheel = 0;
    m_wideOffsets.clear();
    m_wideBarDrag = {};
    if (readActive()) {
        m_readLinePosition = position;
        m_readNeedsStart = true;
    }
    hideFigureBar();
    hideCodeBar();
    clearTableHover();
    takeFigureScales(); // (Another layout, with sizes of its own.)
    // Rows lay out at another width: the column's, or the view's again.
    relayout();
    if (wasActive && !readActive())
        scrollToLinePosition(position);
    setScrollBarsHidden(readActive());
    placeReadControls();
    noteReadScreen();
}

void VisualView::setReadColumns(int columns)
{
    columns = qMax(0, columns);
    if (m_readColumns == columns)
        return;
    const int oldWidth = readActive() ? readLayout().width : 0;
    m_readColumns = columns;
    if (readActive()) {
        if (takeFigureScales() || readLayout().width != oldWidth) {
            hideFigureBar();
            hideCodeBar();
            relayout(); // Figures and text lay out at the new width.
        }
        placeReadControls();
        viewport()->update();
        noteReadScreen();
    }
}

void VisualView::setReadChars(int chars)
{
    chars = qBound(20, chars, 100);
    if (m_readChars == chars)
        return;
    m_readChars = chars;
    if (readActive()) {
        hideFigureBar();
        takeFigureScales(); // (Another number of columns may fit.)
        hideCodeBar();
        relayout(); // (Figures fit the column: renders at the new width.)
        placeReadControls();
        noteReadScreen();
    }
}

int VisualView::readMaxColumns()
{
    return readActive() ? readLayout().fit : 1;
}

int VisualView::readColumnCount()
{
    return readActive() ? readLayout().count : 1;
}

std::pair<int, int> VisualView::readColumnChars()
{
    return readActive() ? readLayout().shownChars : std::pair{columns::minChars, columns::minChars};
}

qreal VisualView::bodyCharWidth() const
{
    // Characters of body text as context() sets it: the text font, zoomed.
    QFont body = theme::textFont();
    body.setPointSizeF(body.pointSizeF() * font().pointSizeF() / theme::editorFont().pointSizeF());
    return QFontMetricsF(body).averageCharWidth();
}

const VisualView::ReadLayout &VisualView::readLayout() const
{
    ReadLayout &l = m_readLayout;
    const QSize size = viewport()->size();
    const qreal fontSize = font().pointSizeF();
    if (l.viewport == size && l.fontSize == fontSize && l.chars == m_readChars && l.columns == m_readColumns
        && l.serial == m_readLayoutSerial)
        return l;
    l = {};
    l.viewport = size;
    l.fontSize = fontSize;
    l.chars = m_readChars;
    l.columns = m_readColumns;
    l.serial = m_readLayoutSerial;
    const auto sizing = columns::sizing(size.width(), bodyCharWidth(), 0, m_readColumns, m_readChars);
    l.width = sizing.textWidth;
    l.fit = sizing.fit;
    l.count = sizing.count;
    l.shownChars = {sizing.chars, sizing.maxChars};
    l.gap = columns::spreadGap(size.width(), l.count, l.width);
    const int total = l.count * l.width + (l.count - 1) * l.gap;
    l.left = (size.width() - total) / 2;
    l.top = readTop;
    l.height = qMax(int(bodyLineHeight() * 2), size.height() - readTop - readBottom);
    return l;
}

qreal VisualView::textWidth() const
{
    return readActive() ? readLayout().width : TextView::textWidth();
}

qreal VisualView::readLineHeight()
{
    const RenderContext &ctx = renderContext();
    return QFontMetricsF(ctx.font).height() * ctx.lineHeight;
}

// ---------------------------------------------------------------------------
// The flow

const md::Screen &VisualView::ensureReadScreen()
{
    if (!m_readFlow) {
        m_readRows = std::make_unique<ReadRows>(this);
        m_readFlow = std::make_unique<md::ReadFlow>(m_readRows.get());
        m_readFlow->setKeptLines(Settings::instance().number(key::readKeptLines));
    }
    static const md::Screen none;
    // (Hidden, the rows wait for the view to be shown.)
    if (!readActive() || m_rowsStale || m_rows.empty())
        return none;
    const ReadLayout &l = readLayout();
    md::Geometry geometry;
    geometry.columns = l.count;
    geometry.height = l.height;
    geometry.width = l.width;
    geometry.gap = l.gap;
    geometry.revision = m_readRevision;
    if (m_readNeedsStart) {
        m_readNeedsStart = false;
        m_readDirty = false;
        if (!(m_readFlow->geometry().key() == geometry.key())) {
            m_readFlow->setGeometry(geometry);
            m_wideOffsets.clear();
        }
        // Where the line position is drawn, at the top of its visual line.
        const auto [row, y] = placeOfLinePosition(m_readLinePosition);
        const QList<int> tops = m_readRows->lineTops(row);
        int top = 0;
        for (const int t : tops) {
            if (t > y + 0.5)
                break;
            top = t;
        }
        m_readFlow->goTo({row, top});
    } else if (const md::Geometry was = m_readFlow->geometry(); !(was.key() == geometry.key())) {
        m_readDirty = false;
        if (was.columns == geometry.columns && was.width == geometry.width && was.height == geometry.height) {
            // Other rows (an edit, a block opened or closed): the text shown
            // stays where it is.
            m_readFlow->setGeometry(geometry, anchoredStart());
        } else {
            m_readFlow->setGeometry(geometry);
            m_wideOffsets.clear(); // (The layout changed: so did what is wide.)
        }
    } else if (m_readDirty) {
        m_readDirty = false;
        m_readFlow->reflow();
    } else {
        return m_readFlow->screen();
    }
    invalidateReadChips();
    const md::Screen &screen = m_readFlow->screen();
    if (screen.start.floatRow >= 0 && screen.start.floatRow < int(m_rows.size()))
        m_readLinePosition = linePositionAt(screen.start.floatRow, 0);
    else if (screen.start.row < int(m_rows.size()))
        m_readLinePosition = linePositionAt(screen.start.row, screen.start.y);
    keepReadAnchor();
    noteReadScreen();
    return screen;
}

const md::Screen &VisualView::readScreen()
{
    return ensureReadScreen();
}

void VisualView::readMoved()
{
    invalidateReadChips();
    const md::Screen &screen = m_readFlow->screen();
    if (screen.start.row < int(m_rows.size()))
        m_readLinePosition = linePositionAt(screen.start.row, screen.start.y);
    m_readDirty = false;
    keepReadAnchor();
    hideReadNote(); // (Its column shows other lines now.)
    viewMoved();
    updateReadControls();
    viewport()->update();
    Q_EMIT scrolled();
    noteReadScreen();
}

int VisualView::sourceLineCount(int line)
{
    LineLayout *layout = layoutForLine(line);
    if (!layout)
        return 1;
    // A very long line is measured in pieces, some by estimate: all of them
    // now, so that its height is not found to be another one later, while
    // the columns are filled. (An edit measures only the piece it is in.)
    while (layout->inPieces() && layout->unmeasuredCount() > 0 && layout->settleOne(0)) { }
    return qMax(1, layout->lineCount());
}

int VisualView::lineTopAt(int rowIndex, qreal y)
{
    const QList<int> tops = m_readRows->lineTops(rowIndex);
    int top = 0;
    for (const int t : tops) {
        if (t > y + 0.5)
            break;
        top = t;
    }
    return top;
}

// Remembers where the screen starts in terms an edit does not change: the
// text there (see trackReadAnchor).
void VisualView::keepReadAnchor()
{
    const md::Position start = m_readFlow->screen().start;
    ReadAnchor anchor;
    if (start.row < int(m_rows.size())) {
        const Row r = m_rows[start.row].row;
        const QTextBlock block = document()->findBlockByNumber(r.firstLine);
        anchor.position = block.position();
        anchor.line = r.firstLine;
        anchor.y = start.y;
        anchor.rendered = r.rendered;
        if (start.y > 0 && r.rendered) {
            // The first character shown, for when the block opens as source.
            // (The same place of the same rendering is not looked up again.)
            const RenderedBlock *rendered = renderedForRow(r);
            if (rendered && rendered == m_readAnchorBlock.lock().get() && m_readAnchor.y == start.y
                && m_readAnchor.position >= 0 && m_readAnchor.text >= 0)
                anchor.text = anchor.position + m_readAnchor.text - m_readAnchor.position;
            else
                anchor.text = hitTestRenderedRow(r, QPointF(0, start.y + 1));
            const Render *render = memoized(r);
            m_readAnchorBlock = render ? render->block : std::shared_ptr<RenderedBlock>();
        } else if (start.y > 0) {
            if (LineLayout *layout = layoutForLine(r.firstLine))
                anchor.text = anchor.position + layout->lineAt(qBound(0, start.y / lineHeight(), layout->lineCount() - 1)).textStart();
        }
    }
    if (start.floatRow >= 0 && start.floatRow < int(m_rows.size()))
        anchor.floatPosition = document()->findBlockByNumber(m_rows[start.floatRow].row.firstLine).position();
    m_readAnchor = anchor;
}

// An edit replaced `removed` characters at `from` by `added`: the anchor
// moves as a cursor kept in place on an insertion does.
void VisualView::trackReadAnchor(int from, int removed, int added)
{
    ReadAnchor &a = m_readAnchor;
    if (a.position < 0)
        return;
    const auto moved = [&](int position) {
        return position <= from ? position : position >= from + removed ? position + added - removed : from;
    };
    if (a.floatPosition >= 0)
        a.floatPosition = moved(a.floatPosition);
    if (from < a.position && from + removed > a.position) {
        // The text around it was replaced (a file read again, a format, an
        // undo of several edits at once): the same line.
        const QTextBlock block = document()->findBlockByNumber(qMin(a.line, document()->blockCount() - 1));
        a.position = block.position();
        a.text = -1;
        a.floatPosition = -1;
    } else if (removed > 0 && from < a.position && from + removed == a.position) {
        // Its line was joined to the one before.
        a.position = a.text = from + added;
        a.joined = true;
    } else {
        a.position = moved(a.position);
        if (a.text >= 0)
            a.text = moved(a.text);
    }
    a.line = document()->findBlock(a.position).blockNumber();
}

// Where the screen starts in the rows as they are now: the same place of the
// same row, or, when the text is in another kind of row (a block opened as
// source, or closed), the line that has the first character shown.
std::optional<md::Position> VisualView::anchoredStart()
{
    const ReadAnchor &a = m_readAnchor;
    if (a.position < 0)
        return std::nullopt;
    const QTextBlock block = document()->findBlock(a.position);
    const int index = rowOfLine(block.blockNumber());
    if (!block.isValid() || index >= int(m_rows.size()))
        return std::nullopt;
    const Row r = m_rows[index].row;
    md::Position start{index, 0};
    const bool sameRow = !a.joined && r.firstLine == block.blockNumber() && (a.y == 0 || r.rendered == a.rendered);
    if (sameRow) {
        if (a.y >= m_readRows->height(index) && a.y > 0)
            start = {index + 1, 0};
        else if (a.y > 0)
            start.y = lineTopAt(index, a.y);
    } else if (const std::optional<CaretPlace> place = caretPlace(a.text >= 0 ? a.text : a.position)) {
        start = {place->row, lineTopAt(place->row, place->rect.center().y())};
    }
    if (a.floatPosition >= 0) {
        // Pictures that moved to the first column still lead it.
        const int picture = rowOfLine(document()->findBlock(a.floatPosition).blockNumber());
        if (picture < start.row && m_readRows->kind(picture) == md::RowKind::Picture)
            start.floatRow = picture;
    }
    return start;
}

void VisualView::readPageForward()
{
    if (!readActive() || ensureReadScreen().empty())
        return;
    m_readFlow->pageForward();
    readMoved();
}

void VisualView::readPageBack()
{
    if (!readActive() || ensureReadScreen().empty())
        return;
    m_readFlow->pageBack();
    readMoved();
}

// Page Up and Page Down in a view that can be edited: the carets on the
// screen go along, each to where it was on the screen before.
void VisualView::readPageWithCarets(bool forward, bool select)
{
    if (!readActive() || ensureReadScreen().empty())
        return;
    const md::Position before = m_readFlow->screen().start;
    const QList<CaretRange> carets = caretRanges();
    const CaretRange primary = primaryCaret();
    QList<QRectF> places;
    for (const CaretRange &caret : carets)
        places.append(caretRect(caret.position));
    forward ? readPageForward() : readPageBack();
    if (m_readFlow->screen().start == before) {
        // Nowhere to turn to: to the end (the start), as in a scrolling view.
        moveCarets(forward ? QTextCursor::End : QTextCursor::Start, select);
        return;
    }
    const int index = int(qMax<qsizetype>(0, carets.indexOf(primary)));
    if (places.at(index).isNull())
        return; // A caret elsewhere stays there.
    QList<CaretRange> moved;
    for (qsizetype i = 0; i < carets.size(); ++i) {
        CaretRange caret = carets.at(i);
        if (!places.at(i).isNull()) {
            caret.position = positionAt(places.at(i).center());
            if (!select)
                caret.anchor = caret.position;
        }
        moved.append(caret);
    }
    setCaretRanges(moved, index);
    viewMoved(); // (The page counts, not where on it the caret landed.)
}

// The view moves on (1) or back (-1) by a column.
bool VisualView::readShift(int direction)
{
    if (!readActive() || ensureReadScreen().empty() || !m_readFlow->shift(direction))
        return false;
    readMoved();
    return true;
}

int VisualView::dragDirection(const QPointF &point)
{
    if (!readActive())
        return TextView::dragDirection(point);
    if (isReadOnly())
        return 0;
    const ReadLayout &l = readLayout();
    const int column = readColumnOf(QRectF(point, QSizeF(0, 0)));
    if (point.y() >= l.top + l.height && column == l.count - 1)
        return 1;
    if (point.y() < l.top && column == 0)
        return -1;
    return 0;
}

// Selecting past the last column, as in the source view's columns: a column
// at a time, slowly enough to read what comes in (one column: a line a tick).
void VisualView::dragTick(const QPointF &point)
{
    if (!readActive())
        return TextView::dragTick(point);
    const int direction = dragDirection(point);
    if (direction == 0)
        return;
    const int interval = readLayout().count > 1 ? columns::dragShiftInterval : 0;
    if (m_readDragShift.isValid() && m_readDragShift.elapsed() < interval)
        return;
    if (readShift(direction))
        m_readDragShift.start();
}

void VisualView::readNudge(int lines)
{
    if (!readActive() || lines == 0 || ensureReadScreen().empty())
        return;
    m_readFlow->nudge(lines);
    readMoved();
}

void VisualView::readToStart()
{
    if (!readActive() || ensureReadScreen().empty())
        return;
    m_readFlow->toStart();
    readMoved();
}

void VisualView::readToEnd()
{
    if (!readActive() || ensureReadScreen().empty())
        return;
    m_readFlow->toEnd();
    readMoved();
}

std::pair<int, int> VisualView::readLineRange()
{
    if (!readActive() || ensureReadScreen().empty())
        return {-1, -1};
    const md::LineRange range = m_readFlow->lineRange();
    return {range.first, range.last};
}

// What the status bar and the bar over the view show changes after a move or
// a new layout; they hear of it once the event (or paint) is done.
void VisualView::noteReadScreen()
{
    if (m_readNewsPending)
        return;
    m_readNewsPending = true;
    QTimer::singleShot(0, this, [this] {
        m_readNewsPending = false;
        ReadNews news;
        if (readActive()) {
            const ReadLayout &layout = readLayout();
            news.fit = layout.fit;
            news.count = layout.count;
            news.chars = layout.shownChars;
            if (m_readFlow && !m_readFlow->screen().empty()) {
                const md::Screen &screen = m_readFlow->screen();
                const md::LineRange range = m_readFlow->lineRange();
                news.start = screen.start;
                news.end = screen.end;
                news.first = range.first;
                news.last = range.last;
            }
        }
        placeReadControls(); // (The columns may have moved: a zoom, a font.)
        if (news == m_readNews)
            return;
        m_readNews = news;
        Q_EMIT readChanged();
    });
}

std::optional<VisualView::CaretPlace> VisualView::caretPlace(int position)
{
    const QTextBlock block = document()->findBlock(position);
    const int index = rowOfLine(block.blockNumber());
    if (!block.isValid() || index >= int(m_rows.size()))
        return std::nullopt;
    const Row r = m_rows[index].row;
    if (!r.rendered) {
        LineLayout *layout = layoutForLine(r.firstLine);
        const int at = position - block.position();
        const LineLayout::Line line = layout ? layout->lineForTextPosition(at) : LineLayout::Line();
        if (!line.isValid())
            return CaretPlace{index, QRectF(0, 0, 2, lineHeight())};
        return CaretPlace{index, QRectF(line.cursorToX(at), line.lineNumber() * lineHeight(), 2, lineHeight())};
    }
    if (m_rows[index].span < 0) // A blank line not open (no focus): it shows nothing.
        return CaretPlace{index, QRectF(0, 0, 2, bodyLineHeight())};
    const Render *render = rendered(r);
    if (!render)
        return std::nullopt;
    return CaretPlace{index, renderedCaretRect(*render, position - document()->findBlockByNumber(r.firstLine).position())};
}

std::vector<VisualView::RowPart> VisualView::rowParts(int index)
{
    std::vector<RowPart> parts;
    if (index < 0 || index >= int(m_rows.size()))
        return parts;
    if (!readActive()) {
        qreal top = 0;
        qreal bottom = 0;
        if (lineBounds(m_rows[index].row.firstLine, &top, &bottom))
            parts.push_back({QPointF(textLeft() - wideOffset(index), top),
                             QRectF(textLeft(), top, textWidth(), bottom - top), 0, false});
        return parts;
    }
    const md::Screen &screen = ensureReadScreen();
    const ReadLayout &l = readLayout();
    for (int c = 0; c < int(screen.columns.size()); ++c) {
        qreal y = l.top;
        const qreal left = l.left + c * (l.width + l.gap);
        const auto &segments = screen.columns[c].segments;
        for (int i = 0; i < int(segments.size()); ++i) {
            const md::Segment &s = segments[i];
            const qreal h = m_readFlow->drawnHeight(s);
            if (s.row == index && s.part == md::Segment::Part::Row) {
                const qreal header = s.repeatHeader ? m_readRows->headerHeight(s.row) : 0;
                if (header > 0)
                    parts.push_back({readOrigin({c, i, y, true}), QRectF(left, y, l.width, header), c, true});
                parts.push_back({readOrigin({c, i, y, false}), QRectF(left, y + header, l.width, h - header), c, false});
            }
            y += h;
        }
    }
    return parts;
}

QRectF VisualView::caretRect(int position)
{
    if (!readActive())
        return TextView::caretRect(position);
    if (ensureReadScreen().empty())
        return {};
    const std::optional<CaretPlace> place = caretPlace(position);
    if (!place)
        return {};
    for (const RowPart &part : rowParts(place->row)) {
        const QRectF rect = place->rect.translated(part.origin);
        // (A caret in a table's header is in the header, not where it is repeated.)
        if (!part.header && rect.center().y() >= part.rect.top() && rect.center().y() < part.rect.bottom())
            return rect;
    }
    return {};
}

int VisualView::readColumnOf(const QRectF &rect)
{
    const ReadLayout &l = readLayout();
    int c = 0;
    while (c + 1 < l.count && rect.center().x() >= l.left + (c + 1) * (l.width + l.gap) - l.gap / 2.0)
        ++c;
    return c;
}

// Moves the screen, if it must, so that a line of a row shows.
void VisualView::showReadLine(int rowIndex, qreal y)
{
    // (A blank line that is not open shows nothing: what follows it does.)
    while (rowIndex + 1 < int(m_rows.size()) && m_readRows->kind(rowIndex) == md::RowKind::Gap) {
        ++rowIndex;
        y = 0;
    }
    const md::Position place{rowIndex, lineTopAt(rowIndex, y)};
    if (m_readFlow->shows(place))
        return;
    m_readFlow->showCaret(place, caretMove());
    readMoved();
}

void VisualView::ensureCursorVisible()
{
    if (!readActive())
        return TextView::ensureCursorVisible();
    // (What the pointer points at is on this screen: no page turns to it.)
    if (m_readPointing || ensureReadScreen().empty()) {
        viewport()->update();
        return;
    }
    if (!isReadOnly()) {
        // The caret's line, as in the source view's columns.
        const int position = primaryCaret().position;
        if (const std::optional<CaretPlace> place = caretPlace(position)) {
            showReadLine(place->row, place->rect.center().y());
            // A wide table or equation slides to it.
            showReadAcross(place->row, place->rect.left(), place->rect.right());
        }
        viewport()->update();
        return;
    }
    // Locked: the screen that starts with the caret's line, if neither it nor
    // its selection is on this one (find, go to line, the outline put it
    // there; Select All does not turn to the end).
    const QTextCursor caret = textCursor();
    const int from = document()->findBlock(caret.selectionStart()).blockNumber();
    const int to = document()->findBlock(caret.selectionEnd()).blockNumber();
    const std::pair<int, int> range = readLineRange();
    if (range.first < 0 || (from <= range.second && to >= range.first)) {
        viewport()->update();
        return;
    }
    m_readFlow->goToLine(caret.blockNumber());
    readMoved();
}

// Slides a block wider than its column so that from `left` to `right` of it
// shows (its left, if both cannot).
void VisualView::showReadAcross(int rowIndex, qreal left, qreal right)
{
    const qreal offset = wideOffset(rowIndex);
    const qreal width = readLayout().width;
    const qreal margin = 2 * bodyCharWidth();
    if (right > offset + width)
        setWideOffset(rowIndex, qMin(right + margin - width, left));
    else if (left < offset)
        setWideOffset(rowIndex, left - margin);
}

int VisualView::lastTextRow()
{
    int last = int(m_rows.size()) - 1;
    // (A blank line with the caret on it is a row of source.)
    const auto blank = [this](const RowInfo &info) {
        return !info.row.rendered && document()->findBlockByNumber(info.row.firstLine).text().trimmed().isEmpty();
    };
    while (last >= 0 && (isSpacerRow(last) || blank(m_rows[last])))
        --last;
    return last;
}

bool VisualView::showsTextEnd()
{
    // (Hidden and edited since, its rows are not the text's.)
    if (m_rowsStale || int(m_lineToRow.size()) != document()->blockCount())
        return false;
    if (!readActive())
        return TextView::showsTextEnd();
    const int last = lastTextRow();
    const md::Screen &screen = ensureReadScreen();
    if (last < 0 || screen.empty() || screen.atEnd)
        return true;
    const md::Position end{last, lineTopAt(last, m_readRows->height(last))};
    return screen.start > end || m_readFlow->shows(end);
}

// (In columns as typing past the last one moves it on.)
void VisualView::showTextEnd()
{
    if (!readActive())
        return TextView::showTextEnd();
    const int last = lastTextRow();
    if (last < 0 || ensureReadScreen().empty())
        return;
    const md::Position end{last, lineTopAt(last, m_readRows->height(last))};
    const md::Position before = m_readFlow->screen().start;
    if (!m_readFlow->shows(end) && m_readFlow->showEnd(end, caretMove()).start != before) {
        const bool following = isFollowing();
        readMoved();
        setFollowing(following);
    }
}

bool VisualView::canFollow() const
{
    return !m_cellEditor && TextView::canFollow();
}

void VisualView::centerCursor()
{
    if (!readActive())
        return TextView::centerCursor();
    ensureCursorVisible();
}

void VisualView::scrollPage(bool forward)
{
    if (!readActive())
        return TextView::scrollPage(forward);
    forward ? readPageForward() : readPageBack();
}

// ---------------------------------------------------------------------------
// Where things are

QRect VisualView::readColumnRect(int column)
{
    if (!readActive())
        return {};
    const ReadLayout &l = readLayout();
    return QRect(l.left + column * (l.width + l.gap), l.top, l.width, l.height);
}

QRect VisualView::readSegmentRect(int column, int index)
{
    const md::Screen &screen = ensureReadScreen();
    if (column < 0 || column >= int(screen.columns.size()))
        return {};
    const auto &segments = screen.columns[column].segments;
    if (index < 0 || index >= int(segments.size()))
        return {};
    const QRect columnRect = readColumnRect(column);
    int y = columnRect.top();
    for (int i = 0; i < index; ++i)
        y += m_readFlow->drawnHeight(segments[i]);
    const md::Segment &s = segments[index];
    if (s.repeatHeader)
        y += m_readRows->headerHeight(s.row);
    return QRect(columnRect.left(), y, columnRect.width(), s.yTo - s.yFrom);
}

VisualView::ReadHit VisualView::readHitAt(const QPointF &point, bool exact)
{
    const md::Screen &screen = ensureReadScreen();
    if (screen.empty())
        return {};
    const ReadLayout &l = readLayout();
    // The column: the nearest, the gaps shared half and half.
    int c = 0;
    while (c + 1 < l.count && point.x() >= l.left + (c + 1) * (l.width + l.gap) - l.gap / 2.0)
        ++c;
    const qreal left = l.left + c * (l.width + l.gap);
    if (exact && (point.x() < left - readMargin || point.x() >= left + l.width + readMargin))
        return {};
    const auto &segments = screen.columns[c].segments;
    qreal y = l.top;
    for (int i = 0; i < int(segments.size()); ++i) {
        const md::Segment &s = segments[i];
        const qreal bottom = y + m_readFlow->drawnHeight(s);
        if (point.y() < bottom || (!exact && i + 1 == int(segments.size()))) {
            if (exact && point.y() < y)
                return {};
            ReadHit hit{c, i, y, false};
            hit.header = s.repeatHeader && point.y() >= y && point.y() < y + m_readRows->headerHeight(s.row);
            return hit;
        }
        y = bottom;
    }
    return {};
}

QPointF VisualView::readOrigin(const ReadHit &hit)
{
    const ReadLayout &l = readLayout();
    const md::Segment &s = m_readFlow->screen().columns[hit.column].segments[hit.index];
    // (A wide table or equation is slid sideways.)
    const qreal left = l.left + hit.column * (l.width + l.gap) - wideOffset(s.row);
    if (hit.header) {
        const RenderedBlock *block = renderedForRow(m_rows[s.row].row);
        return QPointF(left, hit.top - (block ? block->breaks().headerTop : 0));
    }
    const int header = s.repeatHeader ? m_readRows->headerHeight(s.row) : 0;
    return QPointF(left, hit.top + header - s.yFrom);
}

qreal VisualView::wideOffset(int rowIndex)
{
    if (rowIndex < 0 || rowIndex >= int(m_rows.size()) || !m_rows[rowIndex].row.rendered)
        return 0;
    const Row r = m_rows[rowIndex].row;
    // (Kept renders only: the view never renders a block to find this.)
    const Render *render = memoized(r);
    const RenderedBlock *block = render ? render->block.get() : nullptr;
    const qreal range = block ? block->contentWidth() - textWidth() : 0;
    if (range <= 0)
        return 0;
    const auto it = m_wideOffsets.find(r.firstLine);
    return it == m_wideOffsets.end() ? 0 : qBound<qreal>(0, it->second, range);
}

void VisualView::setWideOffset(int rowIndex, qreal offset)
{
    if (rowIndex < 0 || rowIndex >= int(m_rows.size()) || !m_rows[rowIndex].row.rendered)
        return;
    const RenderedBlock *block = renderedForRow(m_rows[rowIndex].row);
    const qreal range = block ? block->contentWidth() - textWidth() : 0;
    if (range <= 0)
        return;
    offset = qBound<qreal>(0, offset, range);
    qreal &kept = m_wideOffsets[m_rows[rowIndex].row.firstLine];
    if (kept == offset)
        return;
    kept = offset;
    hideFigureBar();
    hideCodeBar();
    viewport()->update();
}

const RenderedBlock *VisualView::renderedBlockOfLine(int line)
{
    const Row r = row(rowOfLine(line));
    return r.rendered ? renderedForRow(r) : nullptr;
}

qreal VisualView::readOffsetOfLine(int line)
{
    return wideOffset(rowOfLine(line));
}

bool VisualView::wideScrollAt(const QPointF &point, qreal dx)
{
    if (!readActive()) {
        QPointF origin;
        const int index = rowAtPoint(point, &origin);
        const RenderedBlock *block = index >= 0 && index < int(m_rows.size()) && m_rows[index].row.rendered
                                         ? renderedForRow(m_rows[index].row)
                                         : nullptr;
        // (Not in the margins beside the column, where it is cut off.)
        if (!block || block->contentWidth() <= textWidth() || point.x() < textLeft()
            || point.x() > textLeft() + textWidth())
            return false;
        setWideOffset(index, wideOffset(index) + dx);
        return true;
    }
    if (ensureReadScreen().empty())
        return false;
    const ReadHit hit = readHitAt(point, true);
    if (hit.index < 0)
        return false;
    const md::Segment &segment = m_readFlow->screen().columns[hit.column].segments[hit.index];
    if (segment.part != md::Segment::Part::Row)
        return false;
    const int index = segment.row;
    const RenderedBlock *block = m_rows[index].row.rendered ? renderedForRow(m_rows[index].row) : nullptr;
    if (!block || block->contentWidth() <= readLayout().width)
        return false;
    setWideOffset(index, wideOffset(index) + dx);
    return true;
}

// ---------------------------------------------------------------------------
// The scrollbar of a wide block

QRectF VisualView::readBarOf(const ReadHit &hit)
{
    if (hit.index < 0)
        return {};
    const md::Segment &s = m_readFlow->screen().columns[hit.column].segments[hit.index];
    if (s.part != md::Segment::Part::Row)
        return {};
    const Row r = m_rows[s.row].row;
    const RenderedBlock *block = r.rendered ? renderedForRow(r) : nullptr;
    const ReadLayout &l = readLayout();
    if (!block || block->contentWidth() <= l.width)
        return {};
    // (Only the part of a split table that has the block's bottom shows it.)
    const QRectF track = block->scrollTrack(l.width);
    if (track.isEmpty() || track.top() < s.yFrom || track.bottom() > s.yTo)
        return {};
    ReadHit body = hit;
    body.header = false;
    const qreal left = l.left + hit.column * (l.width + l.gap);
    return track.translated(left, readOrigin(body).y());
}

QRect VisualView::readBarRect(int column, int index)
{
    const md::Screen &screen = ensureReadScreen();
    if (column < 0 || column >= int(screen.columns.size()))
        return {};
    qreal y = readLayout().top;
    const auto &segments = screen.columns[column].segments;
    for (int i = 0; i < int(segments.size()) && i <= index; ++i) {
        if (i == index)
            return readBarOf({column, i, y, false}).toAlignedRect();
        y += m_readFlow->drawnHeight(segments[i]);
    }
    return {};
}

QRectF VisualView::wideBarOf(int rowIndex, const QPointF &rowTopLeft)
{
    const Row r = rowIndex >= 0 && rowIndex < int(m_rows.size()) ? m_rows[rowIndex].row : Row();
    const RenderedBlock *block = r.rendered ? renderedForRow(r) : nullptr;
    if (!block || block->contentWidth() <= textWidth())
        return {};
    return block->scrollTrack(textWidth()).translated(rowTopLeft);
}

std::optional<int> VisualView::wideBarAt(const QPointF &point)
{
    if (readActive()) {
        const std::optional<ReadHit> hit = readBarAt(point);
        if (!hit)
            return std::nullopt;
        return m_readFlow->screen().columns[hit->column].segments[hit->index].row;
    }
    QPointF origin;
    const int index = rowAtPoint(point, &origin);
    if (index < 0 || !wideBarOf(index, origin + QPointF(wideOffset(index), 0)).contains(point))
        return std::nullopt;
    return index;
}

QRectF VisualView::wideBarOfLine(int line)
{
    if (!readActive()) {
        const int index = rowOfLine(line);
        const std::optional<QPointF> origin = rowOrigin(line);
        return origin ? wideBarOf(index, *origin + QPointF(wideOffset(index), 0)) : QRectF();
    }
    // The part of the block's row that shows its bar.
    const md::Screen &screen = ensureReadScreen();
    for (int c = 0; c < int(screen.columns.size()); ++c) {
        qreal y = readLayout().top;
        const auto &segments = screen.columns[c].segments;
        for (int i = 0; i < int(segments.size()); ++i) {
            const md::Segment &s = segments[i];
            const ReadHit hit{c, i, y, false};
            y += m_readFlow->drawnHeight(s);
            if (m_rows[s.row].row.firstLine != line)
                continue;
            const QRectF bar = readBarOf(hit);
            if (!bar.isEmpty())
                return bar;
        }
    }
    return {};
}

std::optional<VisualView::ReadHit> VisualView::readBarAt(const QPointF &point)
{
    if (!readActive() || ensureReadScreen().empty())
        return std::nullopt;
    const ReadHit hit = readHitAt(point, true);
    if (hit.index < 0 || !readBarOf(hit).contains(point))
        return std::nullopt;
    return hit;
}

bool VisualView::wideBarPressed(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return false;
    const std::optional<int> found = wideBarAt(event->position());
    if (!found)
        return false;
    const int index = *found;
    const RenderedBlock *block = renderedForRow(m_rows[index].row);
    const QRectF bar = wideBarOfLine(m_rows[index].row.firstLine);
    const QRectF thumb = RenderedBlock::scrollThumb(bar, block->contentWidth(), wideOffset(index));
    const qreal x = event->position().x();
    // A press on the thumb holds it where it is; elsewhere on the track the
    // thumb comes to the pointer.
    const bool onThumb = x >= thumb.left() && x < thumb.right();
    m_wideBarDrag = {true, m_rows[index].row.firstLine, onThumb ? x - thumb.left() : thumb.width() / 2};
    setFocus(Qt::MouseFocusReason);
    event->accept();
    if (!onThumb)
        wideBarMoved(event);
    viewport()->update();
    return true;
}

bool VisualView::wideBarMoved(QMouseEvent *event)
{
    if (!m_wideBarDrag.active)
        return false;
    if (!(event->buttons() & Qt::LeftButton)) {
        m_wideBarDrag = {}; // (The release went elsewhere.)
        viewport()->update();
        return false;
    }
    // The bar of the block's row, where it shows now.
    const int index = rowOfLine(m_wideBarDrag.line);
    const QRectF bar = wideBarOfLine(m_wideBarDrag.line);
    const RenderedBlock *block = bar.isEmpty() ? nullptr : renderedForRow(m_rows[index].row);
    if (!block)
        return true;
    const qreal thumbWidth = RenderedBlock::scrollThumb(bar, block->contentWidth(), 0).width();
    const qreal room = bar.width() - thumbWidth;
    if (room > 0) {
        const qreal along = qBound<qreal>(0, event->position().x() - m_wideBarDrag.grab - bar.left(), room);
        setWideOffset(index, along / room * (block->contentWidth() - bar.width()));
    }
    event->accept();
    return true;
}

int VisualView::rowAtPoint(const QPointF &point, QPointF *origin)
{
    if (!readActive()) {
        // (A wide diagram is slid sideways.)
        const int index = TextView::rowAtPoint(point, origin);
        origin->rx() -= wideOffset(index);
        return index;
    }
    const ReadHit hit = readHitAt(point, true);
    if (hit.index < 0)
        return -1;
    const md::Segment &s = m_readFlow->screen().columns[hit.column].segments[hit.index];
    if (s.part != md::Segment::Part::Row)
        return -1; // (A chip, a note: no row's.)
    *origin = readOrigin(hit);
    return s.row;
}

int VisualView::positionAt(const QPointF &point)
{
    if (!readActive())
        return TextView::positionAt(point);
    const ReadHit hit = readHitAt(point, false);
    if (hit.index < 0) // A column past the end of the text.
        return isReadOnly() ? 0 : document()->characterCount() - 1;
    const md::Segment &s = m_readFlow->screen().columns[hit.column].segments[hit.index];
    const QPointF origin = readOrigin(hit);
    QPointF local = point - origin;
    // Off the text (a margin, above or below it): the nearest place the
    // column shows (a table's repeated header is its header).
    if (!hit.header)
        local.setY(qBound<qreal>(s.yFrom, local.y(), qMax(s.yFrom, s.yTo - 1)));
    const Row r = m_rows[s.row].row;
    if (r.rendered)
        return hitTestRenderedRow(r, local);
    const QTextBlock block = document()->findBlockByNumber(r.firstLine);
    LineLayout *layout = layoutForLine(r.firstLine);
    if (!layout)
        return block.position();
    const LineLayout::Line line = layout->lineAt(qBound(0, int(local.y() / lineHeight()), layout->lineCount() - 1));
    return block.position() + line.xToCursor(local.x());
}

std::optional<QPointF> VisualView::rowOrigin(int line)
{
    if (!readActive()) {
        qreal top = 0;
        qreal bottom = 0;
        if (!lineBounds(line, &top, &bottom))
            return std::nullopt;
        // (A wide diagram is slid sideways.)
        return QPointF(textLeft() - wideOffset(rowOfLine(line)), top);
    }
    const md::Screen &screen = ensureReadScreen();
    const int index = rowOfLine(line);
    const ReadLayout &l = readLayout();
    for (int c = 0; c < int(screen.columns.size()); ++c) {
        qreal y = l.top;
        const auto &segments = screen.columns[c].segments;
        for (int i = 0; i < int(segments.size()); ++i) {
            if (segments[i].row == index && segments[i].part == md::Segment::Part::Row)
                return readOrigin({c, i, y, false});
            y += m_readFlow->drawnHeight(segments[i]);
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Painting

void VisualView::paintRead(QPaintEvent *event)
{
    QPainter painter(viewport());
    const QColor background = theme::color(theme::Role::editor);
    painter.fillRect(event->rect(), background);
    const md::Screen &screen = ensureReadScreen();
    const ReadLayout &l = readLayout();
    const LinePaintState lineState = linePaintState();
    m_readChips.resize(screen.columns.size());
    std::pair<int, QPointF> hoverStrip{-1, {}}; // The row and top-left of the strip to draw.
    // A thin line down the middle of each gap.
    for (int c = 1; c < int(screen.columns.size()); ++c) {
        painter.fillRect(QRect(columns::dividerX(l.left + c * (l.width + l.gap), l.gap), l.top, 1, l.height),
                         theme::color(theme::Role::divider));
    }
    for (int c = 0; c < int(screen.columns.size()); ++c) {
        const qreal left = l.left + c * (l.width + l.gap);
        const QRectF band(left - readMargin, 0, l.width + 2 * readMargin, viewport()->height());
        if (!band.intersects(event->rect()))
            continue;
        m_readChips[c].clear();
        qreal y = l.top;
        qreal keptBottom = -1;
        const auto &segments = screen.columns[c].segments;
        for (int i = 0; i < int(segments.size()); ++i) {
            const md::Segment &s = segments[i];
            if (s.part != md::Segment::Part::Row) {
                const qreal h = m_readFlow->drawnHeight(s);
                paintReadPart(painter, segments, i, c, QRectF(left, y, l.width, h));
                y += h;
                continue;
            }
            const Row r = m_rows[s.row].row;
            const qreal rowHeight = m_readRows->height(s.row);
            if (s.repeatHeader) {
                // The header row of a table that goes on here, from its own rendering.
                const int header = m_readRows->headerHeight(s.row);
                const RenderedBlock *block = renderedForRow(r);
                painter.save();
                painter.setClipRect(QRectF(left - readMargin, y, l.width + 2 * readMargin, header));
                if (block && block->contentWidth() > l.width)
                    painter.setClipRect(QRectF(left, y, l.width, header), Qt::IntersectClip);
                const QScopedValueRollback<qreal> slide(m_wideSlide, wideOffset(s.row));
                const QScopedValueRollback part(m_paintPart, std::pair(0, 0)); // (The caret shows in the header itself.)
                paintRenderedRow(painter, r, QRectF(left, y - (block ? block->breaks().headerTop : 0), l.width, rowHeight));
                painter.restore();
                y += header;
            }
            const qreal h = s.yTo - s.yFrom;
            if (h > 0 && QRectF(band.left(), y, band.width(), h).intersects(event->rect())) {
                painter.save();
                painter.setClipRect(QRectF(left - readMargin, y, l.width + readMargin + 2, h));
                const QScopedValueRollback part(m_paintPart, std::pair(s.yFrom, s.yTo));
                if (r.rendered) {
                    const RenderedBlock *block = renderedForRow(r);
                    const QRectF rowRect(left, y - s.yFrom, l.width, rowHeight);
                    if (block && block->contentWidth() > l.width) {
                        // A wide table or equation is cut at the column's
                        // edges and slides under its strip; its scrollbar stays.
                        painter.setClipRect(QRectF(left, y, l.width, h), Qt::IntersectClip);
                        {
                            const QScopedValueRollback<qreal> slide(m_wideSlide, wideOffset(s.row));
                            paintRenderedRow(painter, r, rowRect);
                        }
                        const QRectF track = block->scrollTrack(l.width);
                        if (track.top() >= s.yFrom && track.bottom() <= s.yTo) {
                            RenderedBlock::paintScrollBar(painter, track.translated(rowRect.topLeft()),
                                                          block->contentWidth(), wideOffset(s.row),
                                                          m_wideBarDrag.active && m_wideBarDrag.line == r.firstLine);
                        }
                    } else {
                        paintRenderedRow(painter, r, rowRect);
                    }
                } else {
                    // A line of a block open as source (its shade reaches out
                    // of the text at both sides, as in the scrolling view).
                    painter.setClipRect(QRectF(left - readMargin, y, l.width + 2 * readMargin, h));
                    painter.setFont(this->font());
                    paintSourceLine(painter, r.firstLine, QPointF(left, y - s.yFrom),
                                    QRectF(left, y - s.yFrom, l.width, rowHeight),
                                    QRectF(left - readMargin, y, l.width + 2 * readMargin, h).intersected(event->rect()),
                                    lineState);
                }
                painter.restore();
            }
            if (h > 0 && s.yTo < rowHeight && r.rendered) {
                // A table cut here: its line closes the part.
                const RenderedBlock *block = renderedForRow(r);
                const RenderedBlock::TableGrid *grid = block ? block->tableGrid() : nullptr;
                if (grid && block->breaks().table && block->breaks().lineColor.isValid()) {
                    const qreal slide = wideOffset(s.row);
                    const qreal from = qMax<qreal>(left, left + grid->xs.front() - slide);
                    const qreal to = qMin<qreal>(left + l.width, left + grid->xs.back() - slide);
                    if (to > from)
                        painter.fillRect(QRectF(from, y + h - 1, to - from, 1), block->breaks().lineColor);
                }
            }
            if (s.yFrom == 0 && !s.repeatHeader && r.rendered && r.firstLine == m_hoverLine && !m_rows[s.row].chip) {
                // The pointer is over the block: its strip, over the space
                // above it, is drawn after the column's rows.
                const Render *render = rendered(r);
                if (render && render->block && render->block->stripHeight() > 0)
                    hoverStrip = {s.row, QPointF(left, y)};
            }
            if (s.keptTo > s.yFrom) {
                // Lines kept from the page before are shown as any line: the
                // thin line under them is what marks them (greyed, they read
                // as disabled).
                keptBottom = y + qMin(s.keptTo, s.yTo) - s.yFrom;
            }
            y += h;
        }
        if (keptBottom >= 0) {
            // A thin line between them and the new page, in the gap above its first line.
            painter.fillRect(QRectF(left, std::floor(keptBottom) - 1, l.width, 1),
                             theme::color(theme::Role::divider));
        }
    }
    if (hoverStrip.first >= 0) {
        const Render *render = rendered(m_rows[hoverStrip.first].row);
        paintStrip(painter, render->block.get(), render,
                   stripRect(hoverStrip.first, hoverStrip.second, render->block.get()));
    }
    paintReadPictureGlow(painter, event->rect());
}

QFont VisualView::readNoteFont()
{
    QFont font = renderContext().font;
    font.setPointSizeF(font.pointSizeF() * 0.9);
    return font;
}

QString VisualView::readPictureName(int row)
{
    const Row &r = m_rows[row].row;
    const RenderedBlock *block = r.rendered ? renderedForRow(r) : nullptr;
    return block && block->kind() == RenderedBlock::Kind::Image ? tr("Diagram") : tr("Image");
}

int VisualView::readPictureCount(int row)
{
    if (m_readRows->kind(row) != md::RowKind::Picture)
        return 0;
    // (Pictures that stand together are one row.)
    const RenderedBlock *block = renderedForRow(m_rows[row].row);
    return block ? block->groupCount() : 1;
}

// What a chip says, and the notes over and under moved pictures.
QString VisualView::readPartText(const std::vector<md::Segment> &segments, int index)
{
    const md::Segment &s = segments[index];
    const auto [first, last] = m_readFlow->pictureGroup(s.row);
    int total = 0;
    int k = 0; // The picture's place in its group, from 1.
    for (int r = first; r <= last; ++r) {
        if (r == s.row)
            k = total + 1;
        total += readPictureCount(r);
    }
    switch (s.part) {
    case md::Segment::Part::FromNote: {
        const QString from = s.page ? tr("from the previous page") : tr("from the previous column");
        int shown = 0;
        for (int i = index + 1; i < int(segments.size()) && segments[i].part == md::Segment::Part::Row; ++i) {
            shown += readPictureCount(segments[i].row);
        }
        if (k == 1 && shown == total)
            return total == 1 ? tr("%1 %2").arg(readPictureName(s.row), from) : tr("%1 images %2").arg(total).arg(from);
        if (shown <= 1)
            return tr("Image %1 of %2 %3").arg(k).arg(total).arg(from);
        return tr("Images %1\u2013%2 of %3 %4").arg(k).arg(k + shown - 1).arg(total).arg(from);
    }
    case md::Segment::Part::OnNote: {
        const QString where = s.page ? tr("on the next page") : tr("in the next column");
        if (k == total)
            return tr("Image %1 continues %2 \u203A").arg(k).arg(where);
        return tr("Images %1\u2013%2 continue %3 \u203A").arg(k).arg(total).arg(where);
    }
    case md::Segment::Part::Chip:
    case md::Segment::Part::Row:
        break;
    }
    return {};
}

void VisualView::paintReadPart(QPainter &painter, const std::vector<md::Segment> &segments, int index,
                               int column, const QRectF &rect)
{
    const md::Segment &s = segments[index];
    if (s.part == md::Segment::Part::Chip) {
        int lastRow;
        const auto chip = makeReadChip(s.row, column, &lastRow);
        m_readChips[column].push_back({s.row, lastRow, column, chip->chipRect().translated(rect.topLeft())});
        painter.save();
        chip->paint(painter, rect.topLeft(), rect.width(), {});
        painter.restore();
        return;
    }
    painter.save();
    painter.setFont(readNoteFont());
    RenderedBlock::drawSecondaryText(painter, rect.adjusted(sectionIndent(s.row), 0, 0, -2),
                                     Qt::AlignLeft | Qt::AlignBottom | Qt::TextSingleLine, readPartText(segments, index));
    painter.restore();
}

std::unique_ptr<RenderedBlock> VisualView::makeReadChip(int row, int column, int *lastRow)
{
    *lastRow = m_readFlow->pictureGroup(row).second;
    int count = 0;
    for (int r = row; r <= *lastRow; ++r)
        count += readPictureCount(r);
    const QString text = count == 1 ? readPictureName(row) : tr("%1 images").arg(count);
    const bool lastColumn = column + 1 == int(m_readFlow->screen().columns.size());
    const QString where = lastColumn ? tr("\u00B7 on the next page") : tr("\u00B7 in the next column");
    RenderContext ctx = renderContext();
    ctx.indent = sectionIndent(row);
    return RenderedBlock::createChip({text, where}, ctx);
}

int VisualView::readChipAt(const QPointF &point)
{
    if (!readActive() || ensureReadScreen().empty())
        return -1;
    const ReadHit hit = readHitAt(point, true);
    if (hit.index < 0)
        return -1;
    const md::Segment &s = m_readFlow->screen().columns[hit.column].segments[hit.index];
    if (s.part != md::Segment::Part::Chip)
        return -1;
    // On the chip's box, not beside it.
    const auto chip = RenderedBlock::createChip({QStringLiteral("x"), {}}, renderContext());
    const qreal top = hit.top + chip->chipRect().top();
    if (point.y() < top || point.y() >= top + chip->chipRect().height() + 2 * 2)
        return -1;
    return s.row;
}

const VisualView::ReadChip *VisualView::paintedReadChipAt(const QPointF &point) const
{
    if (!readActive() || !m_readFlow || m_readDirty || m_readNeedsStart
        || m_readFlow->geometry().revision != m_readRevision)
        return nullptr;
    for (const auto &column : m_readChips) {
        for (const ReadChip &chip : column) {
            if (chip.box.contains(point))
                return &chip;
        }
    }
    return nullptr;
}

bool VisualView::readChipHovered(QMouseEvent *event)
{
    const ReadChip *chip = paintedReadChipAt(event->position());
    if (isTouchMouse(event))
        return chip != nullptr;
    if (!chip)
        clearReadChipPreview();
    else if (m_readPreviewRow != chip->row || m_readPreviewTouch)
        showReadChipPreview(*chip, false);
    return chip != nullptr;
}

std::optional<VisualView::ReadChip> VisualView::readChipForPress(const QPointF &point)
{
    if (const ReadChip *chip = paintedReadChipAt(point))
        return *chip;
    // A tap can arrive before the repaint queued by a caret or page change.
    const ReadHit hit = readHitAt(point, true);
    if (hit.index < 0)
        return std::nullopt;
    const md::Segment &segment = m_readFlow->screen().columns[hit.column].segments[hit.index];
    if (segment.part != md::Segment::Part::Chip)
        return std::nullopt;
    int lastRow;
    const auto chip = makeReadChip(segment.row, hit.column, &lastRow);
    const QRectF box = chip->chipRect().translated(readColumnRect(hit.column).left(), hit.top);
    if (!box.contains(point))
        return std::nullopt;
    return ReadChip{segment.row, lastRow, hit.column, box};
}

bool VisualView::readChipPressed(QMouseEvent *event)
{
    if (readActive() && event->button() == Qt::LeftButton) {
        if (isTouchMouse(event)) {
            if (const auto chip = readChipForPress(event->position())) {
                event->accept();
                const int row = chip->row;
                // The second tap, or a first with nothing to show (pictures
                // no longer decoded): what a click does.
                if ((m_readPreviewTouch && m_readPreviewRow == row) || !showReadChipPreview(*chip, true)) {
                    clearReadChipPreview();
                    openMovedPictures(row);
                }
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonPress) {
            const int row = readChipAt(event->position());
            clearReadChipPreview();
            if (row >= 0) {
                event->accept();
                openMovedPictures(row);
                return true;
            }
        }
    }
    clearReadChipPreview();
    return false;
}

bool VisualView::eventFilter(QObject *watched, QEvent *event)
{
    // A tap on a page button or elsewhere in the window also dismisses the preview.
    if (m_readPreviewTouch && watched != viewport() && watched->isWidgetType()) {
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick)
            clearReadChipPreview();
        if (event->type() == QEvent::TouchBegin) {
            const auto *touch = static_cast<QTouchEvent *>(event);
            if (touch->points().isEmpty())
                return TextView::eventFilter(watched, event);
            const QPointF point = viewport()->mapFromGlobal(touch->points().front().globalPosition());
            // The touch may pass through a parent before Qt synthesizes a mouse press.
            if (!paintedReadChipAt(point))
                clearReadChipPreview();
        }
    }
    return TextView::eventFilter(watched, event);
}

bool VisualView::showReadChipPreview(ReadChip chip, bool touch)
{
    clearReadChipPreview();
    m_readPreviewRow = chip.row;
    m_readPreviewTouch = touch;
    if (touch)
        qApp->installEventFilter(this);

    const auto cachedBlock = [this](int row) -> const RenderedBlock * {
        const RowInfo &info = m_rows[row];
        if (!info.row.rendered || info.span < 0)
            return nullptr;
        if (const Render *render = memoized(info.row))
            return render->block.get();
        // The row may have left the view's recent renders, but the cache can still hold it.
        const auto key = m_renderKeys.find(info.row.firstLine);
        const Render *render = key != m_renderKeys.end() ? m_cache.object(key->second.key) : nullptr;
        return render ? render->block.get() : nullptr;
    };
    const md::Screen &screen = m_readFlow->screen();
    for (int c = chip.column + 1; c < int(screen.columns.size()); ++c) {
        const auto &segments = screen.columns[c].segments;
        if (segments.empty() || segments.front().part != md::Segment::Part::FromNote
            || segments.front().row < chip.row || segments.front().row > chip.lastRow)
            break;
        const QRect column = readColumnRect(c);
        int y = column.top() + m_readFlow->drawnHeight(segments.front());
        for (size_t i = 1; i < segments.size(); ++i) {
            const md::Segment &segment = segments[i];
            if (segment.row > chip.lastRow || segment.part != md::Segment::Part::Row)
                break;
            const int height = segment.yTo - segment.yFrom;
            if (const RenderedBlock *block = cachedBlock(segment.row)) {
                const QRectF piece(column.left(), y, column.width(), height);
                const QPointF origin(piece.left(), piece.top() - segment.yFrom);
                for (const RenderedBlock::Figure &figure : block->figures()) {
                    const QRectF rect = figure.rect.translated(origin).intersected(piece);
                    if (!rect.isEmpty()) {
                        m_readPictureGlow.append(rect);
                        viewport()->update(rect.adjusted(-glowRoom, -glowRoom, glowRoom, glowRoom).toAlignedRect());
                    }
                }
            }
            y += height;
        }
    }

    // A group can continue on the next page after filling the remaining columns.
    const int next = screen.end.floatRow;
    if (next < chip.row || next > chip.lastRow)
        return !m_readPictureGlow.isEmpty();
    QList<QImage> pictures;
    for (int row = next; row <= chip.lastRow; ++row) {
        if (const RenderedBlock *block = cachedBlock(row))
            pictures.append(block->picturePreviews());
    }
    if (pictures.isEmpty())
        return !m_readPictureGlow.isEmpty();
    if (!m_readChipPreview)
        m_readChipPreview = new ReadChipPreview(this);
    const QRect box(viewport()->mapToGlobal(chip.box.topLeft().toPoint()), chip.box.size().toSize());
    const QScreen *screenAtChip = QGuiApplication::screenAt(box.center());
    m_readChipPreview->showPictures(std::move(pictures), box,
                                   (screenAtChip ? screenAtChip : viewport()->screen())->availableGeometry());
    return true;
}

void VisualView::clearReadChipPreview()
{
    if (m_readPreviewRow < 0)
        return;
    if (m_readPreviewTouch)
        qApp->removeEventFilter(this);
    m_readPreviewTouch = false;
    m_readPreviewRow = -1;
    if (m_readChipPreview)
        m_readChipPreview->clearPictures();
    for (const QRectF &rect : std::as_const(m_readPictureGlow))
        viewport()->update(rect.adjusted(-glowRoom, -glowRoom, glowRoom, glowRoom).toAlignedRect());
    m_readPictureGlow.clear();
}

void VisualView::invalidateReadChips()
{
    clearReadChipPreview();
    m_readChips.clear();
}

void VisualView::paintReadPictureGlow(QPainter &painter, const QRect &dirty)
{
    if (m_readPictureGlow.isEmpty())
        return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    const QColor accent = theme::color(theme::Role::accent);
    for (const QRectF &rect : std::as_const(m_readPictureGlow)) {
        if (!rect.adjusted(-glowRoom, -glowRoom, glowRoom, glowRoom).intersects(dirty))
            continue;
        const QRectF border = rect.adjusted(-1, -1, 1, 1);
        QColor glow = accent;
        for (int width = 10; width >= 4; width -= 2) {
            glow.setAlphaF(accent.alphaF() * (12 - width) / 48);
            painter.setPen(QPen(glow, width));
            painter.drawRoundedRect(border, 3, 3);
        }
        painter.setPen(QPen(accent, 2));
        painter.drawRoundedRect(border, 3, 3);
    }
    painter.restore();
}

// The viewer, for the pictures of a chip's group (from the first of the
// group, so it can step back to those shown in place), at the chip's.
void VisualView::openMovedPictures(int row)
{
    const auto [first, last] = m_readFlow->pictureGroup(row);
    std::vector<ImageViewer::Entry> pictures;
    int index = 0;
    int firstLine = -1;
    int lastLine = -1;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    for (int r = first; r <= last; ++r) {
        if (m_readRows->kind(r) != md::RowKind::Picture)
            continue;
        if (const int span = spanForRow(m_rows[r].row); span >= 0 && span < int(m_model->spans().size())) {
            if (firstLine < 0)
                firstLine = m_model->spans()[span].first;
            lastLine = m_model->spans()[span].last;
        }
        const Render *render = m_rows[r].row.rendered ? rendered(m_rows[r].row) : nullptr;
        const std::shared_ptr<const RenderedBlock> block = render ? render->block : nullptr;
        if (block && block->isPictureGroup()) {
            if (const int last = m_rows[r].lastSpan; last >= 0 && last < int(m_model->spans().size()))
                lastLine = m_model->spans()[last].last;
            if (r == row)
                index = int(pictures.size());
            for (int i = 0; i < block->groupCount(); ++i) {
                const auto one = block->groupPicture(i);
                if (one && !block->pictureOwnSize(*one).isEmpty())
                    pictures.push_back(pictureEntry(block, *one, true));
            }
            continue;
        }
        const auto picture = block ? block->firstPicture() : std::nullopt;
        if (!picture)
            continue;
        // A diagram is drawn as shapes, sharp at any zoom.
        ImageViewer::Entry entry{block->pictureImage(*picture), picture->title, drawInto(block->pictureDrawing()),
                                 block->pictureDrawingSize(), RenderedBlock::pictureVersion(*picture)};
        if (entry.image.isNull())
            continue;
        if (r == row)
            index = int(pictures.size());
        pictures.push_back(std::move(entry));
    }
    QApplication::restoreOverrideCursor();
    if (pictures.empty())
        return;
    ItemRequest request;
    request.firstLine = qMax(0, firstLine);
    request.lastLine = qMax(request.firstLine, lastLine);
    request.set = true;
    request.index = index;
    // (Shared: make() is copied about.)
    auto entries = std::make_shared<std::vector<ImageViewer::Entry>>(std::move(pictures));
    request.make = [entries, index](QWidget *parent) -> QDialog * {
        return new ImageViewer(*entries, index, parent);
    };
    request.refresh = [self = QPointer<VisualView>(this)](QDialog *viewer, const QString &, int first, int last) {
        return self ? self->refreshItem(viewer, ItemRequest::Kind::Figure, QString(), true, first, last)
                    : ItemRefresh();
    };
    showItem(request);
}

// ---------------------------------------------------------------------------
// Controls

void VisualView::placeReadControls()
{
    const bool shown = readActive();
    if (!shown && !m_readBack)
        return;
    if (!m_readBack) {
        const auto make = [this](ReadButton::Direction direction, bool round, const QString &name,
                                 void (VisualView::*move)()) {
            auto *button = new ReadButton(direction, round, viewport());
            button->setObjectName(name);
            connect(button, &QAbstractButton::clicked, this, move);
            return button;
        };
        m_readBack = make(ReadButton::Direction::Left, true, QStringLiteral("ReadPageBack"), &VisualView::readPageBack);
        m_readForward = make(ReadButton::Direction::Right, true, QStringLiteral("ReadPageForward"),
                             &VisualView::readPageForward);
        m_readUp = new ReadButton(ReadButton::Direction::Up, false, viewport());
        m_readUp->setObjectName(QStringLiteral("ReadLineUp"));
        connect(m_readUp, &QAbstractButton::clicked, this, [this] { readNudge(-1); });
        m_readDown = new ReadButton(ReadButton::Direction::Down, false, viewport());
        m_readDown->setObjectName(QStringLiteral("ReadLineDown"));
        connect(m_readDown, &QAbstractButton::clicked, this, [this] { readNudge(1); });
    }
    // (Editing, the arrows and Space are the caret's.)
    const bool editing = !isReadOnly();
    m_readBack->setToolTip(editing ? tr("Previous page (Page Up)") : tr("Previous page (Page Up, Left, Shift+Space)"));
    m_readForward->setToolTip(editing ? tr("Next page (Page Down)") : tr("Next page (Page Down, Right, Space)"));
    m_readUp->setToolTip(editing ? tr("Up one line (Ctrl+Up)") : tr("Up one line (Up, Ctrl+Up)"));
    m_readDown->setToolTip(editing ? tr("Down one line (Ctrl+Down)") : tr("Down one line (Down, Ctrl+Down)"));
    for (QAbstractButton *button : {m_readBack, m_readForward, m_readUp, m_readDown})
        button->setVisible(shown);
    if (!shown)
        return;
    const ReadLayout &l = readLayout();
    const int w = viewport()->width();
    const int h = viewport()->height();
    const int arrowTop = (h - pageArrowSize) / 2;
    m_readBack->move(pageArrowInset, arrowTop);
    m_readForward->move(w - pageArrowInset - pageArrowSize, arrowTop);
    // Over the first column's top-left corner and under the last's bottom-right.
    const int right = l.left + l.count * l.width + (l.count - 1) * l.gap;
    m_readUp->move(l.left - 4, lineButtonTop);
    m_readDown->move(right + 4 - lineButtonSize, h - lineButtonBottom);
    for (QAbstractButton *button : {m_readBack, m_readForward, m_readUp, m_readDown})
        button->raise();
    updateReadControls();
}

void VisualView::updateReadControls()
{
    if (!m_readBack || !readActive() || !m_readFlow)
        return;
    const md::Screen &screen = m_readFlow->screen();
    m_readBack->setEnabled(!screen.empty() && !screen.atStart);
    m_readUp->setEnabled(!screen.empty() && !screen.atStart);
    m_readForward->setEnabled(!screen.empty() && !screen.atEnd);
    m_readDown->setEnabled(!screen.empty() && !screen.atEnd);
}

void VisualView::setReadOnly(bool on)
{
    const justify::Mode before = justifyMode();
    TextView::setReadOnly(on);
    if (justifyMode() != before)
        relayout(); // (Locked, justified paragraphs are broken into other lines.)
    hideReadNote();
    placeReadControls(); // (Their keys changed.)
}

void VisualView::readKeyStarting(QKeyEvent *event)
{
    if (!event->isAutoRepeat())
        m_readCaretKey.noted = false;
    // (Esc closes a block open as source: its text moves, not the caret in it.)
    const QRectF caret = isReadOnly() || event->key() == Qt::Key_Escape ? QRectF() : caretRect(primaryCaret().position);
    m_readCaretKey.column = caret.isNull() ? -1 : readColumnOf(caret);
    if (m_readFlow)
        m_readCaretKey.start = m_readFlow->screen().start;
}

// As in the source view's columns: a key held down that takes the caret to
// another column, the view staying, says so once.
void VisualView::readKeyDone()
{
    const int before = std::exchange(m_readCaretKey.column, -1);
    if (!readActive() || before < 0 || m_readCaretKey.noted)
        return;
    const QRectF caret = caretRect(primaryCaret().position);
    const int column = caret.isNull() ? before : readColumnOf(caret);
    if (column == before || m_readFlow->screen().start != m_readCaretKey.start)
        return;
    m_readCaretKey.noted = true;
    if (!m_readNote)
        m_readNote = new columns::CaretNote(viewport());
    const QRect left = readColumnRect(before);
    m_readNote->showUnder(left.left(), left.top() + left.height() + 2, column > before);
}

void VisualView::hideReadNote()
{
    if (m_readNote)
        m_readNote->hide();
}

// ---------------------------------------------------------------------------
// Keys and wheel

bool VisualView::readKey(QKeyEvent *event)
{
    const auto mods = event->modifiers() & ~Qt::KeypadModifier;
    const bool plain = mods == Qt::NoModifier;
    if (!isReadOnly()) {
        // The other keys are the caret's and the text's; these are as in the
        // source view's columns (TextView::columnsKey).
        const int key = event->key();
        if (key == Qt::Key_PageDown || key == Qt::Key_PageUp) {
            const bool forward = key == Qt::Key_PageDown;
            if (plain || mods == Qt::ShiftModifier)
                readPageWithCarets(forward, !plain);
            else if (mods == Qt::AltModifier)
                forward ? readPageForward() : readPageBack();
            else
                return false;
            return true;
        }
        if ((key == Qt::Key_Down || key == Qt::Key_Up) && mods == Qt::ControlModifier) {
            readNudge(key == Qt::Key_Down ? 1 : -1);
            return true;
        }
        return false;
    }
    switch (event->key()) {
    case Qt::Key_PageDown:
        if (!plain && mods != Qt::AltModifier)
            return false;
        readPageForward();
        return true;
    case Qt::Key_PageUp:
        if (!plain && mods != Qt::AltModifier)
            return false;
        readPageBack();
        return true;
    case Qt::Key_Space:
        if (plain)
            readPageForward();
        else if (mods == Qt::ShiftModifier)
            readPageBack();
        else
            return false;
        return true;
    case Qt::Key_Right:
    case Qt::Key_Left:
        if (!plain)
            return false;
        event->key() == Qt::Key_Right ? readPageForward() : readPageBack();
        return true;
    case Qt::Key_Down:
    case Qt::Key_Up:
        if (!plain && mods != Qt::ControlModifier)
            return false;
        readNudge(event->key() == Qt::Key_Down ? 1 : -1);
        return true;
    case Qt::Key_Home:
    case Qt::Key_End:
        if (mods != Qt::ControlModifier)
            return false;
        event->key() == Qt::Key_Home ? readToStart() : readToEnd();
        return true;
    default:
        return false;
    }
}

qreal VisualView::touchPageLineHeight()
{
    return readActive() ? readLineHeight() : TextView::touchPageLineHeight();
}

void VisualView::touchTurnPage(bool forward)
{
    if (readActive())
        forward ? readPageForward() : readPageBack();
    else
        TextView::touchTurnPage(forward);
}

bool VisualView::touchCanNudge(int direction)
{
    if (!readActive())
        return TextView::touchCanNudge(direction);
    const md::Screen &screen = ensureReadScreen();
    return !screen.empty() && (direction > 0 ? !screen.atEnd : !screen.atStart);
}

bool VisualView::touchNudge(int lines)
{
    if (!readActive())
        return TextView::touchNudge(lines);
    if (ensureReadScreen().empty())
        return false;
    const auto before = m_readFlow->screen().start;
    readNudge(lines);
    return m_readFlow->screen().start != before;
}

bool VisualView::touchSlide(const QPointF &point, qreal dx)
{
    // (Read mode turns the page on a sideways swipe.)
    return !readActive() && wideScrollAt(point, dx);
}

bool VisualView::touchTapActivates(const QPointF &point)
{
    // Picture chips handle each tap through the existing click handler.
    return readActive() && readChipAt(point) >= 0;
}

void VisualView::wheelEvent(QWheelEvent *event)
{
    // Ctrl+wheel zooms as anywhere.
    if (event->modifiers() & Qt::ControlModifier)
        return TextView::wheelEvent(event);
    if (!readActive()) {
        // Sideways over a diagram wider than the column slides it, as in
        // read mode; anything else scrolls the view.
        const bool pixels = !event->pixelDelta().isNull();
        const QPoint delta = pixels ? event->pixelDelta() : event->angleDelta();
        const bool shift = event->modifiers() & Qt::ShiftModifier;
        if (shift || qAbs(delta.x()) > qAbs(delta.y())) {
            const int along = shift && delta.x() == 0 ? delta.y() : delta.x();
            const qreal dx = pixels ? along : along / 120.0 * 3 * bodyLineHeight();
            if (wideScrollAt(event->position(), -dx)) {
                event->accept();
                return;
            }
        }
        return TextView::wheelEvent(event);
    }
    event->accept();
    const bool pixels = !event->pixelDelta().isNull();
    const QPoint delta = pixels ? event->pixelDelta() : event->angleDelta();
    // Sideways (a horizontal wheel or touchpad swipe, or Shift with the wheel)
    // scrolls the wide block under the pointer, and nothing else.
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    if (shift || qAbs(delta.x()) > qAbs(delta.y())) {
        const int along = shift && delta.x() == 0 ? delta.y() : delta.x();
        // A notch is three lines of text, a touchpad's pixels are pixels.
        const qreal dx = pixels ? along : along / 120.0 * 3 * readLineHeight();
        wideScrollAt(event->position(), -dx);
        return;
    }
    // A line a notch; a touchpad's pixels add up to lines of body text.
    if (pixels != m_readWheelPixels) {
        m_readWheelPixels = pixels;
        m_readWheel = 0;
    }
    const int step = pixels ? qMax(1, qRound(readLineHeight())) : 120;
    m_readWheel += delta.y();
    const int notches = m_readWheel / step;
    m_readWheel -= notches * step;
    readNudge(-notches);
}

} // namespace vn
