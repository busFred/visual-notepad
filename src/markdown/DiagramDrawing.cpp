#include "DiagramDrawing.h"

#include "PicturePolicy.h"
#include "vn_core_bridge/lib.h"

#include <QBuffer>
#include <QCache>
#include <QHash>
#include <QLinearGradient>
#include <QMutex>
#include <QMutexLocker>
#include <QPaintDevice>
#include <QPaintEngine>
#include <QRadialGradient>

#include <atomic>
#include <cmath>

namespace vn {

namespace {

// Pictures carried in a diagram are small icons (the C4 person is 48 x 48);
// one that says it is bigger is not decoded. A diagram's text can add
// pictures too: no more different ones, nor pixels of them together, than
// core allows (mermaid.rs: MAX_PICTURES, MAX_PICTURE_PIXELS).
constexpr int maxPictureSide = 4096;
constexpr int maxPictures = 64;
constexpr qint64 maxPicturePixels = 64 * 1024 * 1024;

QTransform toQt(const std::array<float, 6> &m)
{
    // SVG's matrix(a b c d e f): x' = a x + c y + e, y' = b x + d y + f.
    return QTransform(m[0], m[1], m[2], m[3], m[4], m[5]);
}

// A rotation, a uniform scale and a move only: a stroke drawn after it is a
// stroke of the scaled width along the moved path.
bool keepsShape(const QTransform &t, qreal *scale)
{
    if (t.type() > QTransform::TxRotate)
        return false;
    const qreal sx = std::hypot(t.m11(), t.m12());
    const qreal sy = std::hypot(t.m21(), t.m22());
    if (!(sx > 0) || std::abs(sx - sy) > 1e-4 * sx || std::abs(t.m11() * t.m21() + t.m12() * t.m22()) > 1e-4 * sx * sx)
        return false;
    *scale = sx;
    return true;
}

QPainter::CompositionMode compositionMode(quint8 blend)
{
    // As core's DiagramShape::blend; Qt has no hue, saturation, color or
    // luminosity: those draw normally.
    static constexpr QPainter::CompositionMode modes[] = {
        QPainter::CompositionMode_SourceOver, QPainter::CompositionMode_Multiply,
        QPainter::CompositionMode_Screen,     QPainter::CompositionMode_Overlay,
        QPainter::CompositionMode_Darken,     QPainter::CompositionMode_Lighten,
        QPainter::CompositionMode_ColorDodge, QPainter::CompositionMode_ColorBurn,
        QPainter::CompositionMode_HardLight,  QPainter::CompositionMode_SoftLight,
        QPainter::CompositionMode_Difference, QPainter::CompositionMode_Exclusion,
    };
    return blend < std::size(modes) ? modes[blend] : QPainter::CompositionMode_SourceOver;
}

QBrush gradientBrush(const core::DiagramGradient &g)
{
    const auto &v = g.geometry;
    QGradient gradient;
    if (g.radial)
        gradient = QRadialGradient(QPointF(v[0], v[1]), v[2], QPointF(v[3], v[4]), v[5]);
    else
        gradient = QLinearGradient(v[0], v[1], v[2], v[3]);
    gradient.setSpread(g.spread == 1 ? QGradient::ReflectSpread
                       : g.spread == 2 ? QGradient::RepeatSpread
                                       : QGradient::PadSpread);
    QGradientStops stops;
    for (size_t i = 0; i < g.offsets.size() && i < g.colors.size(); ++i)
        stops.append({qBound(0.0, qreal(g.offsets[i]), 1.0), QColor::fromRgba(g.colors[i])});
    gradient.setStops(stops);
    QBrush brush(gradient);
    brush.setTransform(toQt(g.transform));
    return brush;
}

// The picture in `data`, decoded; null if it cannot be or is too big. Its
// pixels are added to *pixels first, and it is not decoded if that makes
// them more than maxPicturePixels (*tooMany is set).
QImage decodePicture(const rust::Vec<uint8_t> &data, qint64 *pixels, bool *tooMany)
{
    QByteArray bytes = QByteArray::fromRawData(reinterpret_cast<const char *>(data.data()), qsizetype(data.size()));
    QBuffer buffer(&bytes);
    // usvg only passes PNG, JPEG, GIF and WebP. Check again at the Qt boundary.
    const QByteArray format = rasterFormat(bytes);
    if (format.isEmpty())
        return {};
    QImageReader reader(&buffer);
    selectFormat(reader, format);
    const QSize size = reader.size();
    if (!size.isValid() || size.width() > maxPictureSide || size.height() > maxPictureSide)
        return {};
    *pixels += qint64(size.width()) * size.height();
    if (*pixels > maxPicturePixels) {
        *tooMany = true;
        return {};
    }
    QImage image = reader.read();
    image.detach(); // Owns its pixels, not the bytes'.
    return image;
}

} // namespace

namespace {
std::atomic<qsizetype> liveDrawingBytes{0};
std::atomic<uint64_t> nextDiagramId{1};
std::atomic<bool> diagramBitmapCacheEnabled{true};
std::atomic<int> diagramCacheHits{0};
std::atomic<int> diagramCacheMisses{0};

constexpr int diagramBitmapCacheMaxKiB = 32 * 1024;
constexpr qint64 diagramBitmapMaxPixels = 4096LL * 4096LL;

struct DiagramBitmapKey
{
    uint64_t id = 0;
    int w = 0;
    int h = 0;
    qint64 dprMilli = 1000;
    bool operator==(const DiagramBitmapKey &) const = default;
};

size_t qHash(const DiagramBitmapKey &k, size_t seed = 0) noexcept
{
    return qHashMulti(seed, k.id, k.w, k.h, k.dprMilli);
}

QMutex &diagramBitmapMutex()
{
    static QMutex mutex;
    return mutex;
}

QCache<DiagramBitmapKey, QImage> &diagramBitmapCache()
{
    static QCache<DiagramBitmapKey, QImage> cache(diagramBitmapCacheMaxKiB);
    return cache;
}

bool canUseDiagramBitmapCache(const QPainter &painter)
{
    if (!diagramBitmapCacheEnabled.load(std::memory_order_relaxed))
        return false;
    const QPaintEngine *engine = painter.paintEngine();
    if (!engine)
        return false;
    const QPaintEngine::Type type = engine->type();
    if (type == QPaintEngine::Pdf || type == QPaintEngine::Picture || type == QPaintEngine::SVG)
        return false;
    if (painter.device() && (painter.device()->devType() == QInternal::Printer
                             || painter.device()->devType() == QInternal::Picture))
        return false;
    if (painter.opacity() < 1.0 || painter.compositionMode() != QPainter::CompositionMode_SourceOver)
        return false;
    const QTransform t = painter.transform();
    return t.type() <= QTransform::TxScale && t.m11() > 0 && t.m22() > 0;
}
}

DiagramDrawing::DiagramDrawing()
    : m_id(nextDiagramId.fetch_add(1, std::memory_order_relaxed))
{
}

qsizetype DiagramDrawing::liveBytes()
{
    return liveDrawingBytes;
}

void DiagramDrawing::setBitmapCacheEnabled(bool enabled)
{
    diagramBitmapCacheEnabled.store(enabled, std::memory_order_relaxed);
}

void DiagramDrawing::clearBitmapCache()
{
    QMutexLocker lock(&diagramBitmapMutex());
    diagramBitmapCache().clear();
    diagramCacheHits.store(0, std::memory_order_relaxed);
    diagramCacheMisses.store(0, std::memory_order_relaxed);
}

int DiagramDrawing::bitmapCacheHits()
{
    return diagramCacheHits.load(std::memory_order_relaxed);
}

int DiagramDrawing::bitmapCacheMisses()
{
    return diagramCacheMisses.load(std::memory_order_relaxed);
}

int DiagramDrawing::bitmapCacheCostKiB()
{
    QMutexLocker lock(&diagramBitmapMutex());
    return int(diagramBitmapCache().totalCost());
}

DiagramDrawing::~DiagramDrawing()
{
    if (m_counted)
        liveDrawingBytes -= m_bytes;
}

std::shared_ptr<const DiagramDrawing> DiagramDrawing::make(const core::DiagramDrawing &d)
{
    auto result = std::make_shared<DiagramDrawing>();
    DiagramDrawing &out = *result;
    out.m_size = QSizeF(d.width, d.height);
    out.m_textSize = std::isfinite(d.font_size) && d.font_size > 0 ? d.font_size : 0;
    // Each different picture decoded once (and counted once), whatever
    // number of entries or shapes have it.
    std::vector<QImage> pictures;
    pictures.reserve(d.pictures.size());
    QHash<QByteArray, size_t> decoded;
    qint64 pixels = 0;
    bool tooMany = false;
    for (const core::DiagramPicture &picture : d.pictures) {
        const QByteArray key = QByteArray::fromRawData(reinterpret_cast<const char *>(picture.data.data()),
                                                       qsizetype(picture.data.size()));
        if (const auto it = decoded.constFind(key); it != decoded.cend()) {
            pictures.push_back(pictures[*it]);
            continue;
        }
        if (decoded.size() >= maxPictures)
            return nullptr;
        decoded.insert(key, pictures.size());
        pictures.push_back(decodePicture(picture.data, &pixels, &tooMany));
        if (tooMany)
            return nullptr;
        out.m_bytes += pictures.back().sizeInBytes();
    }
    // Each clip's area: its rectangle where it is, inside its parent's
    // (always an earlier one; checked, though core makes them right).
    out.m_clips.reserve(d.clips.size());
    for (const core::DiagramClip &c : d.clips) {
        QPainterPath area;
        area.addRect(QRectF(c.rect[0], c.rect[1], c.rect[2], c.rect[3]));
        area = toQt(c.transform).map(area);
        if (c.parent >= 0 && size_t(c.parent) < out.m_clips.size())
            area = area.intersected(out.m_clips[size_t(c.parent)]);
        else if (c.parent >= 0)
            area = QPainterPath();
        out.m_bytes += qsizetype(sizeof(QPainterPath)) + area.elementCount() * qsizetype(sizeof(QPainterPath::Element));
        out.m_clips.push_back(area);
    }
    out.m_shapes.reserve(d.shapes.size());
    size_t verb = 0;
    size_t point = 0;
    for (const core::DiagramShape &s : d.shapes) {
        Shape shape;
        // The outline (bounds checked, though core makes them right).
        const size_t verbsEnd = qMin<size_t>(s.verbs_end, d.verbs.size());
        const size_t pointsEnd = qMin<size_t>(s.points_end, d.points.size());
        const auto take = [&](int floats) {
            if (point + floats > pointsEnd)
                return false;
            point += floats;
            return true;
        };
        const auto at = [&](size_t i) { return QPointF(d.points[i], d.points[i + 1]); };
        for (; verb < verbsEnd; ++verb) {
            const size_t p = point;
            switch (d.verbs[verb]) {
            case 0:
                if (take(2))
                    shape.path.moveTo(at(p));
                break;
            case 1:
                if (take(2))
                    shape.path.lineTo(at(p));
                break;
            case 2:
                if (take(4))
                    shape.path.quadTo(at(p), at(p + 2));
                break;
            case 3:
                if (take(6))
                    shape.path.cubicTo(at(p), at(p + 2), at(p + 4));
                break;
            default:
                shape.path.closeSubpath();
            }
        }
        verb = qMax(verb, size_t(s.verbs_end));
        point = qMax(point, size_t(s.points_end));

        const QTransform transform = toQt(s.transform);
        shape.opacity = s.opacity;
        if (s.clip >= 0 && size_t(s.clip) < out.m_clips.size())
            shape.clip = s.clip;
        shape.mode = compositionMode(s.blend);
        QBrush paint = s.gradient >= 0 && size_t(s.gradient) < d.gradients.size()
                           ? gradientBrush(d.gradients[size_t(s.gradient)])
                           : QBrush(QColor::fromRgba(s.color));
        qreal scale = 1;
        switch (s.kind) {
        case 0: // Fill: an outline moved into place is the same fill.
            shape.kind = Shape::Kind::Fill;
            shape.path.setFillRule(s.even_odd ? Qt::OddEvenFill : Qt::WindingFill);
            shape.path = transform.map(shape.path);
            if (paint.style() != Qt::SolidPattern)
                paint.setTransform(paint.transform() * transform);
            shape.brush = paint;
            break;
        case 1: { // Stroke.
            shape.kind = Shape::Kind::Stroke;
            if (!(s.width > 0))
                continue;
            if (keepsShape(transform, &scale)) {
                shape.path = transform.map(shape.path);
                if (paint.style() != Qt::SolidPattern)
                    paint.setTransform(paint.transform() * transform);
            } else {
                shape.transformed = true;
                shape.transform = transform;
            }
            const Qt::PenCapStyle caps[] = {Qt::FlatCap, Qt::RoundCap, Qt::SquareCap};
            const Qt::PenJoinStyle joins[] = {Qt::MiterJoin, Qt::RoundJoin, Qt::BevelJoin};
            QPen pen(paint, s.width * scale, Qt::SolidLine, caps[qMin<int>(s.cap, 2)], joins[qMin<int>(s.join, 2)]);
            // SVG's limit is on the miter's length over the stroke's width,
            // Qt's on how far it reaches from the join point: half (SVG's
            // default 4 is Qt's 2).
            pen.setMiterLimit(s.miter_limit / 2);
            if (!s.dashes.empty()) {
                // Qt's dashes are in pen widths, and come in pairs.
                QList<qreal> dashes;
                qreal total = 0;
                for (int twice = 0; twice < (s.dashes.size() % 2 ? 2 : 1); ++twice) {
                    for (float dash : s.dashes) {
                        dashes.append(qMax<qreal>(0, dash) / s.width);
                        total += qMax<qreal>(0, dash);
                    }
                }
                if (total > 0) {
                    pen.setDashPattern(dashes);
                    pen.setDashOffset(s.dash_offset / s.width);
                }
            }
            shape.pen = pen;
            break;
        }
        default: // Picture.
            shape.kind = Shape::Kind::Picture;
            if (s.picture < 0 || size_t(s.picture) >= pictures.size() || pictures[size_t(s.picture)].isNull())
                continue;
            shape.picture = pictures[size_t(s.picture)];
            shape.pictureSize = QSizeF(d.pictures[size_t(s.picture)].width, d.pictures[size_t(s.picture)].height);
            shape.transformed = true;
            shape.transform = transform;
            break;
        }
        out.m_bytes += qsizetype(sizeof(Shape)) + shape.path.elementCount() * qsizetype(sizeof(QPainterPath::Element));
        out.m_shapes.push_back(std::move(shape));
    }
    liveDrawingBytes += out.m_bytes;
    out.m_counted = true;
    return result;
}

void DiagramDrawing::draw(QPainter &painter, const QRectF &target) const
{
    if (m_size.isEmpty() || target.isEmpty())
        return;
    if (!canUseDiagramBitmapCache(painter)) {
        drawDirect(painter, target);
        return;
    }
    const QTransform t = painter.transform();
    const qreal deviceDpr = painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
    const qreal scaleX = t.m11() * deviceDpr;
    const qreal scaleY = t.m22() * deviceDpr;
    const int pixW = qMax(1, qCeil(target.width() * scaleX));
    const int pixH = qMax(1, qCeil(target.height() * scaleY));
    const qint64 pixels = qint64(pixW) * pixH;
    const int costKiB = qMax(1, int((pixels * 4 + 1023) / 1024));
    if (pixels > diagramBitmapMaxPixels || costKiB > diagramBitmapCacheMaxKiB / 2) {
        drawDirect(painter, target);
        return;
    }
    const DiagramBitmapKey key{m_id, pixW, pixH, qRound64(deviceDpr * 1000)};
    QImage cached;
    {
        QMutexLocker lock(&diagramBitmapMutex());
        if (const QImage *hit = diagramBitmapCache().object(key)) {
            cached = *hit;
            diagramCacheHits.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (cached.isNull()) {
        diagramCacheMisses.fetch_add(1, std::memory_order_relaxed);
        cached = QImage(QSize(pixW, pixH), QImage::Format_ARGB32_Premultiplied);
        if (cached.isNull()) {
            drawDirect(painter, target);
            return;
        }
        cached.fill(Qt::transparent);
        cached.setDevicePixelRatio(deviceDpr);
        QPainter imgPainter(&cached);
        drawDirect(imgPainter, QRectF(0, 0, target.width() * t.m11(), target.height() * t.m22()));
        imgPainter.end();
        QMutexLocker lock(&diagramBitmapMutex());
        diagramBitmapCache().insert(key, new QImage(cached), qMax(1, int((cached.sizeInBytes() + 1023) / 1024)));
    }
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(QRectF(target.topLeft(), QSizeF(pixW / scaleX, pixH / scaleY)), cached);
    painter.restore();
}

void DiagramDrawing::drawDirect(QPainter &painter, const QRectF &target) const
{
    if (m_size.isEmpty() || target.isEmpty())
        return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.translate(target.topLeft());
    painter.scale(target.width() / m_size.width(), target.height() / m_size.height());
    const QTransform base = painter.transform();
    const qreal opacity = painter.opacity();
    // Printing to PDF has no blend modes: those shapes draw normally there.
    const bool blends = painter.paintEngine() && painter.paintEngine()->hasFeature(QPaintEngine::BlendModes);
    bool moved = false;
    // Inside a clip, a saved state to go back to the caller's clipping (and
    // the base transform) when it ends.
    int clip = -1;
    for (const Shape &shape : m_shapes) {
        if (shape.clip != clip) {
            if (clip >= 0)
                painter.restore();
            clip = shape.clip;
            painter.setTransform(base);
            moved = false;
            if (clip >= 0) {
                painter.save();
                painter.setClipPath(m_clips[size_t(clip)], Qt::IntersectClip);
            }
        }
        if (shape.transformed) {
            painter.setTransform(shape.transform * base);
            moved = true;
        } else if (moved) {
            painter.setTransform(base);
            moved = false;
        }
        painter.setOpacity(opacity * shape.opacity);
        if (blends)
            painter.setCompositionMode(shape.mode);
        switch (shape.kind) {
        case Shape::Kind::Fill:
            painter.fillPath(shape.path, shape.brush);
            break;
        case Shape::Kind::Stroke:
            painter.strokePath(shape.path, shape.pen);
            break;
        case Shape::Kind::Picture:
            painter.drawImage(QRectF(QPointF(0, 0), shape.pictureSize), shape.picture);
            break;
        }
    }
    if (clip >= 0)
        painter.restore();
    painter.restore();
}

QImage DiagramDrawing::toImage(qreal scale, qreal devicePixelRatio) const
{
    const QSizeF size = m_size * scale;
    const QSize pixels(qMax(1, qCeil(size.width() * devicePixelRatio)), qMax(1, qCeil(size.height() * devicePixelRatio)));
    QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(devicePixelRatio);
    QPainter painter(&image);
    drawDirect(painter, QRectF(QPointF(0, 0), size));
    painter.end();
    return image;
}

std::function<void(QPainter &, const QRectF &)> drawInto(std::shared_ptr<const DiagramDrawing> drawing)
{
    if (!drawing)
        return {};
    return [drawing](QPainter &painter, const QRectF &rect) { drawing->draw(painter, rect); };
}

} // namespace vn
