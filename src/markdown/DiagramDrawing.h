// A diagram as shapes (core::mermaid_drawing, core::graphviz_drawing: its
// text already outlines), drawn at any size without losing sharpness, and
// printed as vector graphics, as formulas are.
#pragma once

#include <QBrush>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSizeF>
#include <QTransform>

#include <functional>
#include <memory>
#include <vector>

namespace vn {

namespace core {
struct DiagramDrawing;
}

class DiagramDrawing
{
public:
    // Made on any thread (a worker's); only read afterwards, from any. Null
    // when its pictures are too many or too big (it is too large to draw).
    static std::shared_ptr<const DiagramDrawing> make(const core::DiagramDrawing &drawing);

    // In the diagram's own units: pixels at 100 %.
    QSizeF size() const { return m_size; }
    // The size of its text in the same units; 0 if not known.
    qreal textSize() const { return m_textSize; }
    // Draws it filling `target` (cached as a bitmap on raster/screen devices).
    void draw(QPainter &painter, const QRectF &target) const;
    // Draws vector shapes directly without using the bitmap cache.
    void drawDirect(QPainter &painter, const QRectF &target) const;
    // It `scale` times its size, as pixels at a device pixel ratio.
    QImage toImage(qreal scale, qreal devicePixelRatio = 1) const;
    // Memory it holds, in bytes (about).
    qsizetype bytes() const { return m_bytes; }
    // For tests: the bytes() of all drawings made and not yet deleted.
    static qsizetype liveBytes();
    // Bitmap cache controls and counters (for tests and memory pressure).
    static void setBitmapCacheEnabled(bool enabled);
    static void clearBitmapCache();
    static int bitmapCacheHits();
    static int bitmapCacheMisses();
    static int bitmapCacheCostKiB();

    DiagramDrawing();
    ~DiagramDrawing();
    DiagramDrawing(const DiagramDrawing &) = delete;
    DiagramDrawing &operator=(const DiagramDrawing &) = delete;

private:
    struct Shape
    {
        enum class Kind { Fill, Stroke, Picture } kind = Kind::Fill;
        QPainterPath path; // In the diagram's coordinates unless `transformed`.
        QBrush brush;      // A fill's.
        QPen pen;          // A stroke's.
        QImage picture;    // Drawn over (0, 0) to pictureSize, under `transform`.
        QSizeF pictureSize;
        bool transformed = false;
        QTransform transform; // From the shape's coordinates to the diagram's.
        qreal opacity = 1;
        QPainter::CompositionMode mode = QPainter::CompositionMode_SourceOver;
        int clip = -1; // Index in m_clips, or -1.
    };

    QSizeF m_size;
    qreal m_textSize = 0;
    std::vector<Shape> m_shapes;
    // Areas shapes are drawn inside (core's DiagramClip, inside its parents),
    // in the diagram's coordinates.
    std::vector<QPainterPath> m_clips;
    qsizetype m_bytes = 0;
    uint64_t m_id = 0;
    bool m_counted = false; // In liveBytes()
};

// Draws `drawing` into a rectangle; empty for none (ImageViewer::Entry::draw).
std::function<void(QPainter &, const QRectF &)> drawInto(std::shared_ptr<const DiagramDrawing> drawing);

} // namespace vn
