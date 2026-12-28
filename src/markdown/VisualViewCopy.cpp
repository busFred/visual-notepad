// Copying tables, formulas and code of the visual view as something other
// than their source: the entries of the right-click menu, and the Copy
// button on code boxes. (Ctrl+C on a selection copies the source: TextView.)
#include "VisualView.h"

#include "../Theme.h"
#include "CodeBar.h"
#include "ImageViewer.h"
#include "MarkdownModel.h"
#include "MathMl.h"
#include "MathRenderer.h"

#include <QClipboard>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QToolButton>

#include <cmath>

namespace vn {

namespace {

// A picture of a table: sharp, with a little of the page around it, but no
// more than this many pixels (128 MiB) and no longer than what programs take
// a picture of.
constexpr qreal tablePictureSharpness = 2;
constexpr qreal tablePictureMargin = 8;
constexpr qreal tablePictureMaxPixels = 32.0 * 1024 * 1024;
constexpr qreal tablePictureMaxSide = 32000;

constexpr int codeBarInset = 4;

} // namespace

void VisualView::addToContextMenu(QMenu *menu, const QContextMenuEvent *event)
{
    if (event->reason() == QContextMenuEvent::Keyboard) {
        // What the caret is in or beside.
        const std::optional<CaretPlace> place = caretPlace(textCursor().position());
        if (place) {
            addCopyMenu(menu, place->row, place->rect.center(), true);
            addPicturesMenu(menu, place->row, place->rect.center(), true);
        }
        return;
    }
    QPointF origin;
    const int index = rowAtPoint(event->pos(), &origin);
    addCopyMenu(menu, index, QPointF(event->pos()) - origin, false);
    addPicturesMenu(menu, index, QPointF(event->pos()) - origin, false);
}

void VisualView::addCopyMenu(QMenu *menu, int index, const QPointF &point, bool atCaret)
{
    if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered || m_rows[index].span < 0)
        return;
    const Render *render = rendered(m_rows[index].row);
    if (!render || !render->block)
        return;
    // (Held by the entries: the view may drop its render while the menu is open.)
    const std::shared_ptr<RenderedBlock> block = render->block;
    if (const auto table = block->tableAt(point)) {
        menu->addSeparator();
        menu->addAction(tr("Copy as CSV"), this, [block, table = *table] {
            QGuiApplication::clipboard()->setMimeData(table.text().csvData());
        });
        menu->addAction(tr("Copy as HTML"), this, [block, table = *table] {
            QGuiApplication::clipboard()->setMimeData(table.text().htmlData());
        });
        menu->addAction(tr("Copy as Picture"), this, [this, block, rect = table->rect] { copyPicture(*block, rect); });
    }
    std::optional<RenderedBlock::Formula> formula = block->formulaAt(point);
    if (atCaret && !formula) {
        // A display formula has no places in it; in text the caret stands
        // before or after one.
        formula = block->formula(-1);
        for (const qreal dx : {4.0, -4.0}) {
            if (!formula)
                formula = block->formulaAt(point + QPointF(dx, 0));
        }
    }
    if (formula) {
        menu->addSeparator();
        menu->addAction(tr("Enlarge"), this, [this, line = m_rows[index].row.firstLine, formula = *formula] {
            openFormula(line, formula);
        })->setEnabled(formula->shapes && !formula->shapes->pending);
        menu->addSeparator();
        menu->addAction(tr("Copy LaTeX"), this, [tex = formula->tex] {
            QGuiApplication::clipboard()->setText(tex.trimmed());
        });
        const mathml::Result converted = mathml::fromTex(formula->tex, formula->display);
        QAction *word = menu->addAction(tr("Copy for Word (MathML)"), this, [this, converted] {
            QGuiApplication::clipboard()->setMimeData(mathml::clipboardData(converted.markup));
            if (converted.tagLeftOut)
                Q_EMIT notice(tr("Copied without the equation's number, which Word cannot take over."));
        });
        word->setEnabled(!converted.markup.isEmpty());
        if (converted.markup.isEmpty()) {
            word->setToolTip(tr("This formula uses something that cannot be put in Word: %1").arg(converted.error));
            menu->setToolTipsVisible(true);
        }
    }
    if (isCodeRow(index)) {
        menu->addSeparator();
        menu->addAction(tr("Copy Code"), this, [code = codeOfSpan(m_rows[index].span)] {
            QGuiApplication::clipboard()->setText(code);
        });
    }
}

void VisualView::copyPicture(const RenderedBlock &block, const QRectF &rect)
{
    const QRectF area = rect.adjusted(-tablePictureMargin, -tablePictureMargin, tablePictureMargin, tablePictureMargin);
    const qreal wanted = qMax(tablePictureSharpness, devicePixelRatioF());
    const qreal most = qMin(tablePictureMaxSide / qMax(area.width(), area.height()),
                            std::sqrt(tablePictureMaxPixels / (area.width() * area.height())));
    if (most < 1) {
        Q_EMIT notice(tr("This table is too large to copy as a picture. Copy it as CSV or HTML instead."));
        return;
    }
    const qreal ratio = qMin(wanted, most);
    QImage image((area.size() * ratio).toSize().expandedTo(QSize(1, 1)), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        Q_EMIT notice(tr("There is not enough memory to copy this table as a picture."));
        return;
    }
    image.setDevicePixelRatio(ratio);
    image.fill(theme::color(theme::Role::editor));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    // (Of the text around the table in the block, nothing. The lines around
    // the outer cells are outside their rectangle.)
    painter.setClipRect(rect.adjusted(-2, -2, 2, 2).translated(-area.topLeft()));
    block.paintContent(painter, -area.topLeft());
    painter.end();
    QGuiApplication::clipboard()->setImage(image);
    if (ratio < tablePictureSharpness)
        Q_EMIT notice(tr("The table is very large: its picture was made less sharp to fit."));
}

ImageViewer::Entry VisualView::formulaEntry(const RenderedBlock::Formula &formula)
{
    ImageViewer::Entry entry;
    entry.image = formula.preview();
    entry.title = tr("Equation");
    entry.draw = formula.draw();
    entry.size = formula.viewerSize();
    return entry;
}

QString VisualView::formulaKey(const RenderedBlock::Formula &formula)
{
    return formula.index < 0 ? QString() : QStringLiteral("vn-formula:%1:%2").arg(formula.index).arg(formula.tex);
}

std::optional<RenderedBlock::Formula> VisualView::formulaOfKey(const RenderedBlock &block, const QString &key)
{
    const int index = key.section(u':', 1, 1).toInt();
    const QString tex = key.section(u':', 2);
    const std::optional<RenderedBlock::Formula> there = block.formula(index);
    if (there && there->tex == tex)
        return there;
    // Formulas were added or taken before it, or it was changed itself.
    for (int i = 0; i < block.formulaCount(); ++i) {
        if (std::optional<RenderedBlock::Formula> other = block.formula(i); other->tex == tex)
            return other;
    }
    return there;
}

void VisualView::openFormula(int line, const RenderedBlock::Formula &formula)
{
    const int index = rowOfLine(line);
    const int s = index < int(m_rows.size()) ? m_rows[index].span : -1;
    const auto &spans = m_model->spans();
    if (s < 0 || s >= int(spans.size()))
        return;
    const ImageViewer::Entry entry = formulaEntry(formula);
    if (entry.image.isNull())
        return;
    ItemRequest request;
    request.kind = ItemRequest::Kind::Equation;
    request.firstLine = spans[s].first;
    request.lastLine = spans[s].last;
    request.picture = formulaKey(formula);
    request.make = [entry](QWidget *parent) -> QDialog * {
        return new ImageViewer(std::vector<ImageViewer::Entry>{entry}, 0, parent);
    };
    request.refresh = [self = QPointer<VisualView>(this)](QDialog *viewer, const QString &key, int first, int last) {
        return self ? self->refreshItem(viewer, ItemRequest::Kind::Equation, key, false, first, last) : ItemRefresh();
    };
    showItem(request);
}

// ---------------------------------------------------------------------------
// The Copy button on code

bool VisualView::isCodeRow(int index)
{
    if (index < 0 || index >= int(m_rows.size()) || !m_rows[index].row.rendered || m_rows[index].span < 0
        || m_rows[index].chip)
        return false;
    // (A diagram or an algorithm that shows as a picture is no code; one
    // that could not be drawn shows its source, which can be copied.)
    const Render *render = memoized(m_rows[index].row);
    return render && render->block && render->kind == core::BlockKind::Code
           && render->block->kind() == RenderedBlock::Kind::Code && !render->block->isPending();
}

QString VisualView::codeOfSpan(int span)
{
    const auto &spans = m_model->spans();
    if (span < 0 || span >= int(spans.size()))
        return {};
    const auto textOf = [](const core::Block &block) {
        QString text = QString::fromUtf8(block.text.data(), qsizetype(block.text.size()));
        // (The line end before the closing fence is the fence's.)
        if (text.endsWith(u'\n'))
            text.chop(1);
        return text;
    };
    if (spans[span].block >= 0)
        return textOf(m_model->parsedBlock(spans[span].block));
    // Edited since the last parse.
    for (const core::Block &block : liveBlocks(m_model->sourceText(spans[span].first, spans[span].last))) {
        if (block.kind == core::BlockKind::Code)
            return textOf(block);
    }
    return {};
}

void VisualView::hideCodeBar()
{
    m_codeBarLine = -1;
    if (m_codeBar)
        m_codeBar->hide();
}

void VisualView::updateCodeBar(const QPoint &point)
{
    if (m_codeBar && m_codeBar->isVisible() && m_codeBar->geometry().contains(point))
        return;
    if (!viewport()->rect().contains(point))
        return hideCodeBar();
    // (The strip over a code box counts as the box: the way to a button
    // that reaches over the box's top.)
    QPointF origin;
    const std::optional<StripHit> strip = stripAt(point);
    const int index = strip ? strip->index : rowAtPoint(point, &origin);
    if (!isCodeRow(index))
        return hideCodeBar();
    placeCodeBar(index, point);
}

void VisualView::placeCodeBar(int index, const QPoint &point)
{
    // The rows of the box (a long one is made in parts), and what the column
    // under the pointer shows of them.
    const int span = m_rows[index].span;
    const int column = readActive() ? readColumnOf(QRectF(point, QSizeF(1, 1))) : 0;
    struct Shown
    {
        int row;
        RowPart part;
    };
    std::optional<Shown> top;
    // Up from the row pointed at, as far as the view shows.
    for (int i = index; i >= 0 && m_rows[i].span == span; --i) {
        std::optional<RowPart> here;
        for (const RowPart &part : rowParts(i)) {
            if (part.column == column && !part.header && (!here || part.rect.top() < here->rect.top()))
                here = part;
        }
        if (!here || here->rect.bottom() <= 0)
            break;
        top = Shown{i, *here};
        if (here->rect.top() <= 0)
            break;
    }
    if (!top)
        return hideCodeBar();
    if (!m_codeBar) {
        m_codeBar = new CodeBar(viewport());
        connect(m_codeBar, &CodeBar::copyRequested, this, [this] {
            const int row = m_codeBarLine < 0 ? -1 : rowOfLine(m_codeBarLine);
            if (!isCodeRow(row))
                return;
            QGuiApplication::clipboard()->setText(codeOfSpan(m_rows[row].span));
            m_codeBar->showCopied(true);
        });
        connect(m_codeBar, &CodeBar::pointerLeft, this,
                [this] { updateCodeBar(viewport()->mapFromGlobal(QCursor::pos())); });
    }
    const int line = m_rows[index].row.firstLine;
    const auto &spans = m_model->spans();
    const int first = span < int(spans.size()) ? spans[span].first : line;
    const int before = m_codeBarLine < 0 ? -1 : rowOfLine(m_codeBarLine);
    if (before < 0 || before >= int(m_rows.size()) || m_rows[before].span != span)
        m_codeBar->showCopied(false);
    m_codeBarLine = first;
    m_codeBar->ensurePolished();
    m_codeBar->adjustSize();
    const QSize size = m_codeBar->size();
    const QRectF &shown = top->part.rect;
    const int x = int(shown.right()) - size.width() - codeBarInset;
    const qreal edge = qMax<qreal>(shown.top(), 0);
    int y = int(edge) + codeBarInset;
    // Over the box's top edge instead, where code would be under it: into
    // the space above the box, but not over what is above that. Over a
    // column that goes on with the code there is only the margin.
    const RenderedBlock *block = renderedForRow(m_rows[top->row].row);
    const bool boxTop = m_rows[top->row].row.firstLine == first && shown.top() >= 0
                        && shown.top() <= top->part.origin.y() + 1;
    const bool columnTop = readActive() && shown.top() <= readLayout().top + 1;
    if (block && (boxTop || columnTop)) {
        bool covers = false;
        for (int at = y; at <= y + size.height() && !covers; at += 4) {
            // (The place nearest to the button's left end: the line's end,
            // where that is before the button.)
            const QPointF local(x - top->part.origin.x(), at - top->part.origin.y());
            const std::optional<QRectF> near = block->caretRect(block->hitTest(local));
            covers = near && near->top() <= local.y() && near->bottom() >= local.y()
                     && near->right() > local.x() - 2 * codeBarInset;
        }
        if (covers) {
            const std::optional<QRectF> text = boxTop ? block->caretRect(0) : std::nullopt;
            const qreal textTop = shown.top() + (text ? text->top() : 0);
            const qreal highest = columnTop ? 0 : shown.top() - roomAbove(top->row);
            y = int(qMax(textTop - size.height(), highest));
        }
    }
    m_codeBar->move(qBound(0, x, qMax(0, viewport()->width() - size.width())),
                    qBound(0, y, qMax(0, viewport()->height() - size.height())));
    m_codeBar->show();
    m_codeBar->raise();
}

} // namespace vn
