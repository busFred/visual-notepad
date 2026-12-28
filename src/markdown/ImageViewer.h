// A window of its own to look at one picture up close: wheel to zoom around
// the pointer, drag to pan, double-click to switch between fitting the window
// and actual size. It is an ordinary window (Minimise, Maximise, Close) and
// does not block the window it came from: it can be moved aside, and several
// can be open. The zoom controls are in a strip under the picture; the
// picture's area (contentRect) ends above it.
#pragma once

#include <QDialog>
#include <QImage>
#include <QPointF>
#include <QRect>

#include <functional>
#include <vector>

namespace vn {

class ZoomBar;
class ZoomStrip;
namespace columns {
class PageButton;
}

class ImageViewer : public QDialog
{
    Q_OBJECT

public:
    ImageViewer(const QImage &image, const QString &title, QWidget *parent = nullptr);
    // Several pictures (pictures that go together): ‹ › at the sides, and
    // Left / Right, step through them. Starts at `index`.
    struct Entry
    {
        QImage image;
        QString title;
        // Set for a picture made of shapes (a diagram): draws it into a
        // rectangle, sharp at any zoom, instead of magnifying `image`
        // (which then gives its size).
        std::function<void(QPainter &, const QRectF &)> draw;
        // With `draw`: its size at 100 %, in pixels (else `image` gives it,
        // which may then be a smaller picture of it).
        QSizeF size;
        // The version of the file `image` was read from, if it was (see
        // RenderedBlock::pictureVersion): what a refresh compares to keep it.
        QString version;
        // Without an `image`: reads it, each time it comes to be shown. Of
        // many pictures only the one shown is held.
        std::function<QImage()> load;
    };
    ImageViewer(std::vector<Entry> pictures, int index, QWidget *parent = nullptr);

    int index() const { return m_index; }
    int count() const { return int(m_pictures.size()); }
    const std::vector<Entry> &pictures() const { return m_pictures; }
    void step(int by);
    // Shows picture `index` (clamped) of a set.
    void showPicture(int index);
    // Puts `pictures` in place of the ones shown (the document changed), at
    // `index`; a zoom the user chose stays, a fitted picture is fitted again.
    void setPictures(std::vector<Entry> pictures, int index);
    // The picture shown, at its size at 100 % (a diagram drawn from its
    // shapes on the background it is shown on), e.g. to copy it.
    QImage image() const;

    // Display scale: logical pixels per image pixel.
    qreal scale() const { return m_scale; }
    qreal fitScale() const;
    void zoomAt(const QPointF &anchor, qreal factor);
    void fit();
    void actualSize(const QPointF &anchor);
    // The part of the window the picture is shown in: all but the strip.
    QRect contentRect() const;

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void setScale(qreal scale, const QPointF &anchor, const QPointF &pan = {});
    void panBy(const QPointF &delta);
    void toggleActualSize(const QPointF &anchor);
    QPointF windowCentre() const;
    qreal lowestScale() const;
    void refresh(); // Repaint, and bring the controls up to date.
    void clampOffset();
    void showIndex(int index, bool keepZoom = false);
    // The ‹ › buttons, made when there is more than one picture.
    void makeSteps();
    void placeSteps();
    void placeStrip();
    void resizeToPicture(); // The window sized for m_size

    ZoomStrip *m_strip = nullptr;
    ZoomBar *m_bar = nullptr;
    QImage m_image;
    std::function<void(QPainter &, const QRectF &)> m_draw; // See Entry::draw.
    QSizeF m_size; // At 100 %, in pixels (Entry::size, else the image's)
    qreal m_scale = 1;
    QPointF m_offset; // Where the image's top-left is, in widget coordinates.
    bool m_fitted = true; // Keep fitting when the window is resized.
    bool m_panning = false;
    QPointF m_lastPos;
    std::vector<Entry> m_pictures; // Empty: one picture.
    int m_index = 0;
    QString m_loaded; // Entry::version of `m_image`, if load() made it.
    columns::PageButton *m_back = nullptr;
    columns::PageButton *m_forward = nullptr;
};

} // namespace vn
