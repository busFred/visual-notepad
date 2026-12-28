#include "ImageViewer.h"

#include "ViewerTouch.h"
#include "ZoomBar.h"
#include "../editor/ReadControls.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace vn {

namespace {

constexpr qreal maxScale = 32;
constexpr qreal margin = 12; // Around a fitted picture.

} // namespace

ImageViewer::ImageViewer(const QImage &image, const QString &title, QWidget *parent)
    : QDialog(parent)
    , m_image(image)
    , m_size(image.size())
{
    useOrdinaryWindow(this);
    setWindowTitle(title);
    setAttribute(Qt::WA_DeleteOnClose);
    setCursor(Qt::OpenHandCursor);
    setMinimumSize(320, 180);

    // The controls are in a strip under the picture.
    m_strip = new ZoomStrip(this);
    m_bar = m_strip->bar();
    // Never narrower than the bar, which a small picture's window would cut.
    setMinimumWidth(qMax(minimumWidth(), m_bar->sizeHint().width() + int(2 * margin)));
    resizeToPicture();

    connect(m_bar, &ZoomBar::fitRequested, this, [this] { fit(); });
    connect(m_bar, &ZoomBar::zoomOutRequested, this, [this] { zoomAt(windowCentre(), 1 / 1.25); });
    connect(m_bar, &ZoomBar::zoomInRequested, this, [this] { zoomAt(windowCentre(), 1.25); });
    connect(m_bar, &ZoomBar::actualSizeRequested, this, [this] { actualSize(windowCentre()); });
    connect(m_bar, &ZoomBar::sliderMoved, this, [this](qreal fraction) {
        // Exponential: every step is the same relative change.
        const qreal low = lowestScale();
        setScale(low * std::pow(maxScale / low, fraction), windowCentre());
    });
    new ViewerTouch(this, [this](const QPointF &delta) { panBy(delta); },
                    [this](qreal factor, const QPointF &from, const QPointF &to) {
                        setScale(m_scale * factor, from, to - from);
                    },
                    [this](const QPointF &at) { toggleActualSize(at); });
}

// An entry's size at 100 %: its own (a diagram's, drawn), else its picture's.
static QSizeF sizeOf(const ImageViewer::Entry &entry, const QImage &image)
{
    return entry.draw && !entry.size.isEmpty() ? entry.size : QSizeF(image.size());
}

void ImageViewer::resizeToPicture()
{
    resize(viewerWindowSize(m_size / devicePixelRatioF(), QSize(int(2 * margin), int(2 * margin) + m_strip->height()), this));
}

ImageViewer::ImageViewer(std::vector<Entry> pictures, int index, QWidget *parent)
    : ImageViewer(QImage(), QString(), parent)
{
    m_pictures = std::move(pictures);
    makeSteps();
    showIndex(qBound(0, index, qMax(0, count() - 1)));
    if (!m_pictures.empty()) {
        // The window is as large as the first one shown needs.
        resizeToPicture();
        fit();
    }
}

void ImageViewer::makeSteps()
{
    if (m_pictures.size() < 2 || m_back)
        return;
    m_back = new columns::PageButton(columns::PageButton::Direction::Left, true, this);
    m_back->setObjectName(QStringLiteral("ViewerBack"));
    m_back->setToolTip(tr("Previous picture (Left)"));
    connect(m_back, &QAbstractButton::clicked, this, [this] { step(-1); });
    m_forward = new columns::PageButton(columns::PageButton::Direction::Right, true, this);
    m_forward->setObjectName(QStringLiteral("ViewerForward"));
    m_forward->setToolTip(tr("Next picture (Right)"));
    connect(m_forward, &QAbstractButton::clicked, this, [this] { step(1); });
    m_back->show();
    m_forward->show();
}

void ImageViewer::step(int by)
{
    if (count() > 1)
        showIndex(qBound(0, m_index + by, count() - 1));
}

void ImageViewer::showPicture(int index)
{
    if (count() > 0)
        showIndex(qBound(0, index, count() - 1));
}

void ImageViewer::setPictures(std::vector<Entry> pictures, int index)
{
    if (pictures.empty())
        return;
    m_pictures = std::move(pictures);
    makeSteps();
    // A set that became one picture keeps no steps to take.
    if (m_back) {
        m_back->setVisible(count() > 1);
        m_forward->setVisible(count() > 1);
    }
    showIndex(qBound(0, index, count() - 1), true);
}

QImage ImageViewer::image() const
{
    if (!m_draw)
        return m_image;
    // The shapes at 100 %, at most 4096 pixels on the longer side.
    QSizeF size = m_size;
    if (size.width() > 4096 || size.height() > 4096)
        size.scale(4096, 4096, Qt::KeepAspectRatio);
    QImage drawn(size.toSize().expandedTo(QSize(1, 1)), QImage::Format_ARGB32_Premultiplied);
    drawn.fill(palette().color(QPalette::Base));
    QPainter painter(&drawn);
    painter.setRenderHint(QPainter::Antialiasing);
    m_draw(painter, QRectF(QPointF(0, 0), size));
    return drawn;
}

void ImageViewer::showIndex(int index, bool keepZoom)
{
    if (m_pictures.empty())
        return;
    m_index = index;
    const Entry &entry = m_pictures[index];
    if (!entry.image.isNull() || !entry.load) {
        m_image = entry.image;
        m_loaded.clear();
    } else if (entry.version.isEmpty() || entry.version != m_loaded) {
        // (The same file shown again, as after an edit, is not read again.)
        QApplication::setOverrideCursor(Qt::WaitCursor);
        m_image = entry.load();
        QApplication::restoreOverrideCursor();
        m_loaded = entry.version;
    }
    m_draw = entry.draw;
    m_size = sizeOf(entry, m_image);
    setWindowTitle(count() > 1 ? tr("%1 (%2 of %3)").arg(entry.title).arg(index + 1).arg(count()) : entry.title);
    if (m_back) {
        m_back->setEnabled(index > 0);
        m_forward->setEnabled(index + 1 < count());
    }
    if (keepZoom && !m_fitted) {
        clampOffset();
        refresh();
        return;
    }
    fit();
}

void ImageViewer::placeSteps()
{
    if (!m_back)
        return;
    const QRect content = contentRect();
    const int top = (content.height() - columns::pageArrowSize) / 2;
    m_back->move(columns::pageArrowInset, top);
    m_forward->move(content.width() - columns::pageArrowInset - columns::pageArrowSize, top);
    m_back->raise();
    m_forward->raise();
}

QRect ImageViewer::contentRect() const
{
    return QRect(0, 0, width(), qMax(0, height() - (m_strip ? m_strip->height() : 0)));
}

void ImageViewer::placeStrip()
{
    m_strip->setGeometry(0, height() - m_strip->height(), width(), m_strip->height());
}

QPointF ImageViewer::windowCentre() const
{
    return QRectF(contentRect()).center();
}

qreal ImageViewer::lowestScale() const
{
    return qMin(fitScale(), m_scale);
}

void ImageViewer::refresh()
{
    const qreal low = lowestScale();
    m_bar->setZoom(std::log(m_scale / low) / std::log(maxScale / low), qRound(m_scale * devicePixelRatioF() * 100));
    placeStrip();
    placeSteps();
    update();
}

qreal ImageViewer::fitScale() const
{
    if (m_size.isEmpty())
        return 1;
    const QRect content = contentRect();
    const qreal w = qMax<qreal>(1, content.width() - 2 * margin);
    const qreal h = qMax<qreal>(1, content.height() - 2 * margin);
    // Small pictures stay at their real size rather than blow up.
    return std::min({w / m_size.width(), h / m_size.height(), 1 / devicePixelRatioF()});
}

void ImageViewer::fit()
{
    m_fitted = true;
    m_scale = fitScale();
    const QRect content = contentRect();
    m_offset = QPointF(content.width() - m_size.width() * m_scale, content.height() - m_size.height() * m_scale) / 2;
    refresh();
}

void ImageViewer::actualSize(const QPointF &anchor)
{
    setScale(1 / devicePixelRatioF(), anchor);
}

void ImageViewer::zoomAt(const QPointF &anchor, qreal factor)
{
    setScale(m_scale * factor, anchor);
}

void ImageViewer::setScale(qreal scale, const QPointF &anchor, const QPointF &pan)
{
    // Zooming out past the fitted size has nothing to show.
    scale = qBound(lowestScale(), scale, maxScale);
    // The image point under the anchor stays under it.
    const QPointF imagePoint = (anchor - m_offset) / m_scale;
    m_scale = scale;
    m_offset = anchor + pan - imagePoint * m_scale;
    m_fitted = std::abs(m_scale - fitScale()) < 1e-9;
    clampOffset();
    refresh();
}

void ImageViewer::clampOffset()
{
    // A picture smaller than the content area is centred; a larger one cannot
    // be dragged off so that the area shows empty space beside it.
    const QSizeF shown(m_size * m_scale);
    auto clamp = [](qreal offset, qreal image, qreal view) {
        return image <= view ? (view - image) / 2 : qBound(view - image, offset, qreal(0));
    };
    const QRect content = contentRect();
    m_offset = QPointF(clamp(m_offset.x(), shown.width(), content.width()), clamp(m_offset.y(), shown.height(), content.height()));
}

void ImageViewer::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (m_fitted)
        fit();
}

void ImageViewer::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    if (m_fitted)
        fit();
    else {
        clampOffset();
        refresh();
    }
}

void ImageViewer::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const QRect content = contentRect();
    painter.setClipRect(content);
    painter.fillRect(content, palette().color(QPalette::Base));
    const QRectF shown(m_offset, m_size * m_scale);
    if (m_draw) {
        m_draw(painter, shown);
        return;
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform, m_scale * devicePixelRatioF() < 4);
    painter.drawImage(shown, m_image);
}

void ImageViewer::wheelEvent(QWheelEvent *event)
{
    const qreal steps = event->angleDelta().y() / 120.0;
    if (steps == 0)
        return;
    zoomAt(event->position(), std::pow(1.2, steps));
    event->accept();
}

void ImageViewer::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_panning = true;
    m_lastPos = event->position();
    setCursor(Qt::ClosedHandCursor);
}

void ImageViewer::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_panning)
        return;
    panBy(event->position() - m_lastPos);
    m_lastPos = event->position();
}

void ImageViewer::panBy(const QPointF &delta)
{
    m_offset += delta;
    clampOffset();
    update();
}

void ImageViewer::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_panning = false;
    setCursor(Qt::OpenHandCursor);
}

void ImageViewer::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    toggleActualSize(event->position());
}

void ImageViewer::toggleActualSize(const QPointF &anchor)
{
    if (m_fitted && std::abs(fitScale() - 1 / devicePixelRatioF()) > 1e-9)
        actualSize(anchor);
    else
        fit();
}

void ImageViewer::keyPressEvent(QKeyEvent *event)
{
    const QPointF center = windowCentre();
    switch (event->key()) {
    case Qt::Key_Plus:
    case Qt::Key_Equal:
        zoomAt(center, 1.25);
        break;
    case Qt::Key_Minus:
        zoomAt(center, 1 / 1.25);
        break;
    case Qt::Key_0:
        fit();
        break;
    case Qt::Key_1:
        actualSize(center);
        break;
    case Qt::Key_Left:
    case Qt::Key_PageUp:
        if (count() > 1) {
            step(-1);
            break;
        }
        QDialog::keyPressEvent(event);
        break;
    case Qt::Key_Right:
    case Qt::Key_PageDown:
        if (count() > 1) {
            step(1);
            break;
        }
        QDialog::keyPressEvent(event);
        break;
    default:
        // Escape closes a window of its own; shown in a tab, the key is the tab's.
        if (isWindow())
            QDialog::keyPressEvent(event);
        else
            QWidget::keyPressEvent(event);
    }
}

} // namespace vn
