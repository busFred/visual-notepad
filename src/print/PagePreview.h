// The page in the Print window's preview, on white paper with a thin border:
// fitted to the widget, or at a zoom of its size (the widget then as large as
// the page and its margins, in a scroll area).
#pragma once

#include <QEvent>
#include <QImage>
#include <QWidget>

#include <functional>

namespace vn::print {

class PagePreview : public QWidget
{
public:
    explicit PagePreview(QWidget *parent);

    // Room around the page, in pixels.
    static constexpr int margin = 12;

    // Draws a page `width` device pixels wide.
    std::function<QImage(int width)> render;
    // Ctrl + the wheel: steps of zoom (up is in).
    std::function<void(int steps)> zoomed;
    // Drawn over the page (the painter in widget coordinates).
    std::function<void(QPainter &painter)> over;
    // A mouse button pressed, moved or released, or the pointer going over
    // the page or away (Leave), at a place on the paper in points.
    std::function<void(QEvent::Type type, const QPointF &at)> pointer;
    // A key pressed or released while the page has the focus, or the focus
    // gone (null): whether it was used.
    std::function<bool(QKeyEvent *event)> key;

    void setPaper(const QSizeF &paper);
    void setZoom(qreal zoom);
    qreal zoom() const { return m_zoom; }
    void invalidate();
    // Where the page is drawn, in widget coordinates.
    QRect pageRect() const;
    // Between the paper's points and the widget's pixels.
    qreal scale() const;
    QRectF toWidget(const QRectF &points) const;
    QPointF toPaper(const QPointF &at) const;
    // The page as it is drawn, and how many of its pixels are in a point.
    const QImage &image() const { return m_image; }
    qreal imageScale() const { return m_paper.isEmpty() ? 1 : m_image.width() / m_paper.width(); }

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private:
    // The page at the zoom: 1 is its size on the screen (72 points an inch).
    QSize zoomedSize() const;
    void updateSize();

    QSizeF m_paper;
    qreal m_zoom = 0;
    QImage m_image;
    int m_imageWidth = 0; // As asked for
    int m_wheel = 0;
};

} // namespace vn::print
