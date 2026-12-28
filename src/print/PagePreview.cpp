#include "print/PagePreview.h"

#include "Theme.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

namespace vn::print {

PagePreview::PagePreview(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("PrintPreview"));
    setAccessibleName(tr("Page preview"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(120, 160);
    setMouseTracking(true);
}

void PagePreview::setPaper(const QSizeF &paper)
{
    if (paper != m_paper) {
        m_paper = paper;
        invalidate();
        updateSize();
    }
}

void PagePreview::setZoom(qreal zoom)
{
    if (zoom != m_zoom) {
        m_zoom = zoom;
        invalidate();
        updateSize();
    }
}

void PagePreview::invalidate()
{
    m_image = QImage();
    update();
}

QRect PagePreview::pageRect() const
{
    if (m_paper.isEmpty())
        return {};
    QSize size;
    if (m_zoom > 0) {
        size = zoomedSize();
    } else {
        const QRectF area = QRectF(rect()).adjusted(margin, margin, -margin, -margin);
        if (area.isEmpty())
            return {};
        const qreal scale = qMin(area.width() / m_paper.width(), area.height() / m_paper.height());
        size = QSize(qMax(1, qRound(m_paper.width() * scale)), qMax(1, qRound(m_paper.height() * scale)));
    }
    return QRect(QPoint(qMax(margin, (width() - size.width()) / 2), margin), size);
}

qreal PagePreview::scale() const
{
    return m_paper.isEmpty() ? 1 : pageRect().width() / m_paper.width();
}

QRectF PagePreview::toWidget(const QRectF &points) const
{
    const qreal s = scale();
    return QRectF(pageRect().topLeft() + points.topLeft() * s, points.size() * s);
}

QPointF PagePreview::toPaper(const QPointF &at) const
{
    return (at - pageRect().topLeft()) / qMax<qreal>(1e-6, scale());
}

bool PagePreview::event(QEvent *event)
{
    if (event->type() == QEvent::Leave && pointer)
        pointer(QEvent::Leave, {});
    return QWidget::event(event);
}

void PagePreview::paintEvent(QPaintEvent *)
{
    const QRect page = pageRect();
    if (page.isEmpty() || !render)
        return;
    const qreal ratio = devicePixelRatioF();
    const int width = qRound(page.width() * ratio);
    if (m_image.isNull() || m_imageWidth != width) {
        m_image = render(width);
        m_imageWidth = width;
    }
    QPainter painter(this);
    // Scaled up where a very large page was drawn smaller (renderPage).
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(QRectF(page), m_image);
    if (over) {
        painter.save();
        painter.setClipRect(page);
        over(painter);
        painter.restore();
    }
    painter.setPen(theme::color(theme::Role::divider));
    painter.drawRect(page.adjusted(-1, -1, 0, 0));
}

void PagePreview::wheelEvent(QWheelEvent *event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        m_wheel += event->angleDelta().y();
        const int steps = m_wheel / QWheelEvent::DefaultDeltasPerStep;
        m_wheel -= steps * QWheelEvent::DefaultDeltasPerStep;
        if (steps != 0 && zoomed)
            zoomed(steps);
        event->accept();
        return;
    }
    event->ignore(); // The scroll area scrolls.
}

void PagePreview::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !pointer) {
        event->ignore();
        return;
    }
    if (focusPolicy() != Qt::NoFocus)
        setFocus(Qt::MouseFocusReason); // (Escape and the arrow keys are the page's.)
    pointer(QEvent::MouseButtonPress, toPaper(event->position()));
}

void PagePreview::mouseMoveEvent(QMouseEvent *event)
{
    if (pointer)
        pointer(QEvent::MouseMove, toPaper(event->position()));
}

void PagePreview::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && pointer)
        pointer(QEvent::MouseButtonRelease, toPaper(event->position()));
}

void PagePreview::keyPressEvent(QKeyEvent *event)
{
    if (!key || !key(event))
        event->ignore(); // (The scroll area's, then the window's.)
}

void PagePreview::keyReleaseEvent(QKeyEvent *event)
{
    if (!key || !key(event))
        event->ignore();
}

void PagePreview::focusOutEvent(QFocusEvent *event)
{
    QWidget::focusOutEvent(event);
    if (key)
        key(nullptr);
}

QSize PagePreview::zoomedSize() const
{
    const qreal pixels = m_zoom * logicalDpiX() / 72.0;
    return QSize(qMax(1, qRound(m_paper.width() * pixels)), qMax(1, qRound(m_paper.height() * pixels)));
}

void PagePreview::updateSize()
{
    // Zoomed, as large as the page: the scroll area scrolls it.
    if (m_zoom > 0 && !m_paper.isEmpty())
        setMinimumSize(zoomedSize() + QSize(2 * margin, 2 * margin));
    else
        setMinimumSize(120, 160);
}

} // namespace vn::print
