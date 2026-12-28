#include "markdown/PictureLayout.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace vn::together {

namespace {

// Of the column's width, how high a row of pictures is by choice; and the
// least and the most of that, in lines of text.
constexpr qreal rowPart = 1 / 3.0;
constexpr qreal leastLines = 4;
constexpr qreal mostLines = 11;
// A row of few narrow pictures may be this much higher than that.
constexpr qreal tallest = 2.25;
// A picture this much lower than the row stands in it at its own size;
// one only a little lower brings the row down to it.
constexpr qreal muchLower = 0.6;
constexpr qreal tileAspect = 1.5; // Width to height.
constexpr qreal leastSize = 0.3;
constexpr qreal mostSize = 5;
constexpr int mostInRow = 24;

QSizeF knownSize(const QSizeF &own, const Options &o)
{
    // One not known yet is taken for an ordinary picture, larger than its place.
    return own.width() >= 1 && own.height() >= 1 ? own : QSizeF(200 * o.lineHeight, 200 * o.lineHeight / tileAspect);
}

qreal gapOf(const Options &o)
{
    return qMax<qreal>(4, qRound(o.lineHeight * 0.35));
}

qreal byChoice(const Options &o)
{
    return qBound(leastLines * o.lineHeight, o.width * rowPart, mostLines * o.lineHeight);
}

qreal captionHeight(const Options &o, int index, qreal width)
{
    return o.captionHeight ? o.captionHeight(index, width) : 0;
}

// Under a caption, before the next row: more than between two pictures, so
// that it is seen which one it is of.
qreal rowGap(const Options &o, bool captions)
{
    return captions ? qRound(o.lineHeight * 0.6) : gapOf(o);
}

// How high a picture is in a row `height` high: never higher than it is, nor
// wider than the column.
qreal heightIn(const QSizeF &own, qreal height, const Options &o)
{
    return qMin(qMin(height, own.height()), own.height() * o.width / own.width());
}

// The room a picture takes in a row `height` high: no less than a few words
// under it need.
qreal cellWidth(const QSizeF &own, qreal height, const Options &o)
{
    return qMin(o.width, qMax(own.width() * heightIn(own, height, o) / own.height(), 2.5 * o.lineHeight));
}

qreal widthOf(const std::vector<QSizeF> &own, int first, int last, qreal height, const Options &o)
{
    qreal width = gapOf(o) * (last - first);
    for (int i = first; i <= last; ++i)
        width += cellWidth(own[i], height, o);
    return width;
}

// The height at which pictures first to last fill the column, or `most`.
qreal fillHeight(const std::vector<QSizeF> &own, int first, int last, qreal most, const Options &o)
{
    qreal height = most;
    if (widthOf(own, first, last, most, o) > o.width) {
        qreal low = 1;
        qreal high = most;
        for (int i = 0; i < 40 && high - low > 0.01; ++i) {
            const qreal middle = (low + high) / 2;
            (widthOf(own, first, last, middle, o) > o.width ? high : low) = middle;
        }
        height = low;
    }
    // The height all of them have at their own size, if that is not far off.
    qreal shared = height;
    qreal highest = 0;
    for (int i = first; i <= last; ++i) {
        if (own[i].height() >= height * muchLower)
            shared = qMin(shared, own[i].height());
        highest = qMax(highest, heightIn(own[i], height, o));
    }
    return qMin(shared, highest);
}

struct Band
{
    int first = 0;
    int last = 0;
    qreal height = 0;
};

// Pictures into rows: the breaks with the least total cost, where a row
// lower than `wanted` costs, and so does one that leaves the column empty.
std::vector<Band> bands(const std::vector<QSizeF> &own, qreal wanted, qreal most, const Options &o)
{
    const int n = int(own.size());
    struct Best
    {
        qreal cost = std::numeric_limits<qreal>::max();
        int from = 0;
        qreal height = 0;
    };
    std::vector<Best> best(n + 1);
    best[0].cost = 0;
    for (int end = 1; end <= n; ++end) {
        qreal highest = 0; // (None is enlarged: a row of small ones is as high as they are.)
        for (int first = end - 1; first >= qMax(0, end - mostInRow); --first) {
            highest = qMax(highest, heightIn(own[first], own[first].height(), o));
            const qreal could = qMin(wanted, highest);
            // A row too low to be better than the best so far is not looked at
            // closer: finding its height takes the time in a long group.
            const qreal allowed = best[end].cost - best[first].cost;
            if (allowed <= 0)
                continue;
            const qreal least = could * (1 - std::sqrt(qMin<qreal>(1, allowed)));
            if (least > 0 && least < most && widthOf(own, first, end - 1, least, o) > o.width)
                continue;
            const qreal height = fillHeight(own, first, end - 1, most, o);
            const qreal low = qMax<qreal>(0, (could - height) / could);
            const qreal empty = qMax<qreal>(0, 1 - widthOf(own, first, end - 1, qMin(height, wanted * 1.25), o) / o.width);
            const qreal cost = best[first].cost + low * low + empty * empty;
            if (cost < best[end].cost - 1e-9)
                best[end] = {cost, first, height};
        }
    }
    std::vector<Band> result;
    for (int end = n; end > 0; end = best[end].from)
        result.insert(result.begin(), Band{best[end].from, end - 1, best[end].height});
    // The last row, with fewer pictures, is no higher than the one before.
    if (result.size() > 1)
        result.back().height = qMin(result.back().height, result[result.size() - 2].height);
    return result;
}

qreal highestOf(const std::vector<Band> &rows)
{
    return std::max_element(rows.begin(), rows.end(), [](const Band &a, const Band &b) { return a.height < b.height; })->height;
}

qreal mostOf(const Options &o)
{
    return o.mostHeight > 0 ? o.mostHeight : 1e6;
}

Layout sideBySide(const std::vector<QSizeF> &own, const Options &o)
{
    const qreal wanted = byChoice(o);
    std::vector<Band> rows = bands(own, wanted, qMin(mostOf(o), wanted * tallest), o);
    if (o.size != 1) {
        const qreal most = qMin(mostOf(o), highestOf(rows) * o.size);
        rows = bands(own, most, most, o);
    }
    Layout layout;
    layout.cells.resize(own.size());
    qreal y = 0;
    bool captions = false;
    for (size_t r = 0; r < rows.size(); ++r) {
        if (r > 0)
            y += rowGap(o, captions);
        const auto [first, last, height] = rows[r];
        qreal x = (o.width - qMin(o.width, widthOf(own, first, last, height, o))) * o.align;
        const qreal top = y;
        qreal under = 0;
        for (int i = first; i <= last; ++i) {
            const qreal h = heightIn(own[i], height, o);
            const qreal room = cellWidth(own[i], height, o);
            const QSizeF size(own[i].width() * h / own[i].height(), h);
            Cell &cell = layout.cells[i];
            // On the row's foot, over its text.
            cell.picture = QRectF(QPointF(x, top + height - size.height()), size);
            cell.box = cell.picture;
            cell.row = int(r);
            if (const qreal text = captionHeight(o, i, room); text > 0) {
                cell.caption = QRectF(x, top + height, room, text);
                under = qMax(under, text);
            }
            x += room + gapOf(o);
        }
        captions = under > 0;
        y = top + height + under;
        layout.rows.push_back({top, y, first, last});
    }
    layout.height = y;
    return layout;
}

// Equal boxes `width` wide, `columns` in a row.
void placeBoxes(Layout &layout, int count, int columns, const QSizeF &box, qreal y, const Options &o)
{
    const qreal gap = gapOf(o);
    const int shown = qMin(count, columns);
    const qreal left = qMax<qreal>(0, o.width - shown * box.width() - (shown - 1) * gap) * o.align;
    for (int i = 0; i < count; ++i) {
        const int row = i / columns;
        const qreal top = y + row * (box.height() + gap);
        Cell cell;
        cell.box = QRectF(QPointF(left + (i % columns) * (box.width() + gap), top), box);
        cell.row = row;
        layout.cells.push_back(cell);
        if (i % columns == 0)
            layout.rows.push_back({top, top + box.height(), i, i});
        layout.rows.back().last = i;
    }
    layout.height = layout.rows.back().bottom;
}

Layout equalTiles(const std::vector<QSizeF> &own, const Options &o)
{
    const int n = int(own.size());
    const qreal gap = gapOf(o);
    const qreal wanted = byChoice(o) * tileAspect * o.size;
    const auto tileWidth = [&](int columns) { return (o.width - (columns - 1) * gap) / columns; };
    // As many in a row as makes them about as large as wanted, and leaves
    // little of the last row empty.
    int columns = 1;
    qreal least = std::numeric_limits<qreal>::max();
    for (int c = 1; c <= qMin(n, mostInRow); ++c) {
        const qreal off = std::log(tileWidth(c) / wanted);
        const qreal empty = qreal((c - n % c) % c) / c;
        const qreal cost = off * off + (o.size == 1 ? empty * empty / 2 : 0);
        if (cost < least) {
            least = cost;
            columns = c;
        }
    }
    QSizeF tile(tileWidth(columns), tileWidth(columns) / tileAspect);
    if (tile.height() > mostOf(o))
        tile = QSizeF(mostOf(o) * tileAspect, mostOf(o));
    Layout layout;
    placeBoxes(layout, n, columns, tile, 0, o);
    for (int i = 0; i < n; ++i) {
        // Covering the tile, in its middle; a smaller one stays as it is.
        Cell &cell = layout.cells[i];
        const qreal scale = qMin<qreal>(1, qMax(tile.width() / own[i].width(), tile.height() / own[i].height()));
        cell.picture = QRectF(QPointF(), own[i] * scale);
        cell.picture.moveCenter(cell.box.center());
        cell.box = cell.box.intersected(cell.picture);
    }
    return layout;
}

QSizeF fitted(const QSizeF &own, qreal width, qreal height)
{
    return own * qMin<qreal>(1, qMin(width / own.width(), height / own.height()));
}

Layout oneLarge(const std::vector<QSizeF> &own, const Options &o)
{
    const int n = int(own.size());
    const qreal gap = gapOf(o);
    // The small ones: four in a narrow column, no larger in a wide one.
    const int columns = qMax(4, int((o.width + gap) / (4.5 * o.lineHeight + gap)));
    const qreal small = (o.width - (columns - 1) * gap) / columns;
    const QSizeF box(small, qRound(small / tileAspect));
    // (The small ones and the text show with the large one.)
    const qreal mostHigh = qMax(4 * o.lineHeight, mostOf(o) - box.height() - 2 * gap) * qMin<qreal>(1, o.size);
    const qreal mostWide = o.width * qMin<qreal>(1, o.size);
    // One height for all of them, so that a click moves neither the small ones
    // nor the text below: what the picture in the middle, by height, needs. A
    // tall one among wide ones is then no higher than they are, instead of
    // leaving a hole over each of them.
    std::vector<qreal> heights;
    for (const QSizeF &size : own)
        heights.push_back(fitted(size, mostWide, mostHigh).height());
    std::nth_element(heights.begin(), heights.begin() + n / 2, heights.end());
    const qreal stage = heights[n / 2];
    Layout layout;
    const int large = qBound(0, o.large, n - 1);
    const QSizeF size = fitted(own[large], mostWide, stage);
    layout.large = QRectF(QPointF((o.width - size.width()) * o.align, stage - size.height()), size);
    placeBoxes(layout, n, columns, box, stage + gap, o);
    for (int i = 0; i < n; ++i) {
        Cell &cell = layout.cells[i];
        cell.picture = QRectF(QPointF(), fitted(own[i], box.width(), box.height()));
        cell.picture.moveCenter(cell.box.center());
    }
    if (const qreal text = captionHeight(o, large, o.width); text > 0) {
        layout.largeCaption = QRectF(0, layout.height, o.width, text);
        layout.height += text;
    }
    return layout;
}

} // namespace

Layout layOut(const std::vector<QSizeF> &own, const Options &options)
{
    if (own.empty())
        return {};
    std::vector<QSizeF> sizes;
    sizes.reserve(own.size());
    for (const QSizeF &size : own)
        sizes.push_back(knownSize(size, options));
    Options o = options;
    o.width = qMax<qreal>(1, o.width);
    o.size = qBound(leastSize, o.size, mostSize);
    switch (o.together) {
    case PicturesTogether::OneLarge:
        return oneLarge(sizes, o);
    case PicturesTogether::EqualTiles:
        return equalTiles(sizes, o);
    case PicturesTogether::SideBySide:
    case PicturesTogether::OneBelowTheOther: // (Not laid out here.)
        break;
    }
    return sideBySide(sizes, o);
}

std::optional<qreal> nextSize(const std::vector<QSizeF> &own, const Options &options, int direction)
{
    // How large the pictures are together (their places, not their texts).
    const auto shown = [&](qreal size) {
        Options o = options;
        o.size = size;
        o.captionHeight = nullptr;
        const Layout layout = layOut(own, o);
        qreal area = layout.large.width() * layout.large.height();
        if (o.together != PicturesTogether::OneLarge) {
            for (const Cell &cell : layout.cells)
                area += cell.box.width() * cell.box.height();
        }
        return area;
    };
    const qreal now = shown(options.size);
    // A step that shows nothing (the row is as wide as the column, and no
    // picture has gone to another yet) is passed over.
    for (int step = qRound(options.size * 10) + direction; step >= qRound(leastSize * 10) && step <= qRound(mostSize * 10);
         step += direction) {
        const qreal size = step / 10.0;
        const qreal area = shown(size);
        if (direction < 0 ? area < now * 0.98 : area > now * 1.02)
            return size;
    }
    return std::nullopt;
}

namespace {

// A row on paper: each picture's size, and the room it has (its text is as
// wide as that).
struct PaperRow
{
    int first = 0;
    int last = 0;
    std::vector<QSizeF> pictures;
    std::vector<qreal> rooms;
    qreal height = 0; // Of the highest picture.
    int count() const { return last - first + 1; }
    qreal width(qreal gap) const { return std::accumulate(rooms.begin(), rooms.end(), gap * (count() - 1)); }
};

qreal shareOf(const PaperOptions &o, int index)
{
    return size_t(index) < o.shares.size() ? o.shares[size_t(index)] : 0;
}

// A picture alone in its row is as wide as this.
qreal aloneWidth(const QSizeF &own, qreal most, const PaperOptions &o)
{
    const qreal width = o.enlarge ? o.width : qMin(own.width(), o.width);
    return qMin(width, most * own.width() / own.height());
}

// Pictures first to last in one row, none higher than `most`; `shares`: with
// the widths given by choice. `room`: the width of each room where they are
// equally wide (0: as fills the row).
PaperRow paperRow(const std::vector<QSizeF> &own, int first, int last, qreal most, const PaperOptions &o, bool shares,
                  qreal room = 0)
{
    PaperRow row{first, last, {}, {}, 0};
    const int count = row.count();
    row.pictures.resize(size_t(count));
    row.rooms.resize(size_t(count));
    const auto aspect = [&](int i) { return own[size_t(first + i)].width() / own[size_t(first + i)].height(); };
    const auto place = [&](int i, qreal width, qreal takes) {
        width = qMin(width, most * aspect(i));
        row.pictures[size_t(i)] = QSizeF(width, width / aspect(i));
        row.rooms[size_t(i)] = qMax(width, takes);
        row.height = qMax(row.height, width / aspect(i));
    };
    if (count == 1) {
        const qreal share = shares ? shareOf(o, first) : 0;
        const qreal width = share > 0 ? qMin<qreal>(1, share) * o.width : aloneWidth(own[size_t(first)], most, o);
        place(0, width, qMin(o.width, qMax(width, o.width * 0.25)));
        return row;
    }
    const qreal space = qMax<qreal>(1, o.width - o.gap * (count - 1));
    // The widths by choice first: the others keep some room beside them, and
    // where every one has a choice the row is full (to a rounding).
    std::vector<qreal> chosen(static_cast<size_t>(count), 0);
    qreal sum = 0;
    int free = 0;
    for (int i = 0; i < count; ++i) {
        chosen[size_t(i)] = shares ? qBound<qreal>(0, shareOf(o, first + i), 1) : 0;
        sum += chosen[size_t(i)];
        free += chosen[size_t(i)] <= 0;
    }
    const qreal mostChosen = 1 - free * leastShare;
    if (sum > mostChosen || (free == 0 && sum > 0.96)) {
        for (qreal &c : chosen)
            c *= mostChosen / sum;
        sum = mostChosen;
    }
    for (int i = 0; i < count; ++i) {
        if (chosen[size_t(i)] > 0)
            place(i, chosen[size_t(i)] * space, chosen[size_t(i)] * space);
    }
    if (free == 0)
        return row;
    const qreal rest = (1 - sum) * space;
    // None is enlarged past its own size (unless asked).
    const auto widest = [&](int i) { return o.enlarge ? rest : qMin(rest, own[size_t(first + i)].width()); };
    if (!o.sameHeight) {
        const qreal each = room > 0 ? qMin(room, rest / free) : rest / free;
        for (int i = 0; i < count; ++i) {
            if (chosen[size_t(i)] <= 0)
                place(i, qMin(each, widest(i)), each);
        }
        return row;
    }
    // One height that fills the row: those that would be larger than they
    // are stay so, and the others share what that leaves.
    std::vector<bool> fixed(size_t(count), false);
    qreal height = most;
    for (int round = 0; round <= count; ++round) {
        qreal left = rest;
        qreal aspects = 0;
        for (int i = 0; i < count; ++i) {
            if (chosen[size_t(i)] > 0)
                continue;
            if (fixed[size_t(i)])
                left -= widest(i);
            else
                aspects += aspect(i);
        }
        if (aspects <= 0)
            break;
        height = qMin(most, qMax<qreal>(1, left / aspects));
        bool more = false;
        for (int i = 0; i < count; ++i) {
            if (chosen[size_t(i)] <= 0 && !fixed[size_t(i)] && aspect(i) * height > widest(i) + 0.01)
                fixed[size_t(i)] = more = true;
        }
        if (!more)
            break;
    }
    // One only a little lower brings the row down to its height.
    for (int i = 0; i < count; ++i) {
        if (const qreal highest = widest(i) / aspect(i); chosen[size_t(i)] <= 0 && highest < height && highest >= height * muchLower)
            height = highest;
    }
    // (A very narrow one has room for a few letters under it.)
    const qreal narrowest = qMin(rest / free, o.width * 0.06);
    for (int round = 0; round < 8; ++round) {
        qreal total = 0;
        for (int i = 0; i < count; ++i) {
            if (chosen[size_t(i)] <= 0)
                total += qMax(narrowest, qMin(aspect(i) * height, widest(i)));
        }
        if (total <= rest + 0.01)
            break;
        height *= rest / total;
    }
    for (int i = 0; i < count; ++i) {
        if (chosen[size_t(i)] <= 0)
            place(i, qMin(aspect(i) * height, widest(i)), narrowest);
    }
    return row;
}

// Which pictures go in which row (the first of each): `perRow` in each, or
// the rows that take the least paper with every picture large enough.
std::vector<int> paperRows(const std::vector<QSizeF> &own, qreal most, const PaperOptions &o)
{
    const int n = int(own.size());
    const auto alone = [&](int i) { return shareOf(o, i) >= 1; };
    std::vector<int> firsts;
    if (o.perRow > 0) {
        for (int i = 0, inRow = 0; i < n; ++i) {
            if (inRow == 0 || inRow >= o.perRow || alone(i) || alone(i - 1)) {
                firsts.push_back(i);
                inRow = 0;
            }
            ++inRow;
        }
        return firsts;
    }
    struct Best
    {
        qreal cost = std::numeric_limits<qreal>::max();
        int from = 0;
    };
    std::vector<Best> best(size_t(n) + 1);
    best[0].cost = 0;
    for (int end = 1; end <= n; ++end) {
        for (int first = end - 1; first >= qMax(0, end - mostInPaperRow); --first) {
            if (first < end - 1 && (alone(first) || alone(end - 1)))
                break;
            const PaperRow row = paperRow(own, first, end - 1, most, o, false);
            bool large = true;
            qreal used = 0;
            for (int i = first; i < end; ++i) {
                const QSizeF &size = row.pictures[size_t(i - first)];
                used += size.width();
                large = large && (first == end - 1 || std::sqrt(size.width() * size.height()) >= o.least
                                  || size.width() >= aloneWidth(own[size_t(i)], most, o) - 0.5);
            }
            if (!large)
                continue;
            // Its height, more for what it leaves empty; the last one, with
            // fewer pictures, is made lower (see layOutOnPaper).
            const qreal high = end == n && first > 0 ? qMin(row.height, o.width / 3) : row.height;
            const qreal empty = qBound<qreal>(0, 1 - used / qMax<qreal>(1, o.width - o.gap * (end - 1 - first)), 1);
            const qreal cost = best[size_t(first)].cost + high * (1 + empty) + 2 * o.gap;
            if (cost < best[size_t(end)].cost - 1e-9)
                best[size_t(end)] = {cost, first};
        }
    }
    for (int end = n; end > 0; end = best[size_t(end)].from)
        firsts.insert(firsts.begin(), best[size_t(end)].from);
    return firsts;
}

} // namespace

Layout layOutOnPaper(const std::vector<QSizeF> &own, const PaperOptions &options)
{
    Layout layout;
    if (own.empty())
        return layout;
    PaperOptions o = options;
    o.width = qMax<qreal>(1, o.width);
    std::vector<QSizeF> sizes;
    for (const QSizeF &size : own)
        sizes.push_back(size.width() >= 1 && size.height() >= 1 ? size : QSizeF(o.width, o.width / tileAspect));
    const qreal most = o.mostHeight > 0 ? o.mostHeight : 1e6;
    const std::vector<int> firsts = paperRows(sizes, most, o);
    layout.cells.resize(sizes.size());
    qreal y = 0;
    bool text = false;
    PaperRow before;
    for (size_t r = 0; r < firsts.size(); ++r) {
        const int first = firsts[r];
        const int last = r + 1 < firsts.size() ? firsts[r + 1] - 1 : int(sizes.size()) - 1;
        // The last row, with fewer pictures, has them no larger than the one
        // before, instead of filling the width.
        qreal highest = most;
        qreal room = 0;
        const bool fewer = r > 0 && r + 1 == firsts.size() && last - first + 1 < before.count();
        if (fewer && o.sameHeight)
            highest = qMin(most, before.height);
        else if (fewer)
            room = *std::max_element(before.rooms.begin(), before.rooms.end());
        PaperRow row;
        std::vector<qreal> texts(size_t(last - first + 1), 0);
        qreal under = 0;
        for (int round = 0; round < 4; ++round) {
            row = paperRow(sizes, first, last, highest, o, true, room);
            if (fewer && !o.sameHeight && row.count() == 1 && shareOf(o, first) <= 0 && row.pictures[0].width() > room) {
                row.pictures[0] *= room / row.pictures[0].width();
                row.rooms[0] = room;
                row.height = row.pictures[0].height();
            }
            under = 0;
            for (int i = first; o.captionHeight && i <= last; ++i) {
                texts[size_t(i - first)] = o.captionHeight(i, row.rooms[size_t(i - first)]);
                under = qMax(under, texts[size_t(i - first)]);
            }
            // With its text it is no higher than allowed.
            if (row.height + under <= most + 0.01)
                break;
            highest = qMax<qreal>(most / 4, qMin(highest, row.height) - (row.height + under - most) - 1);
        }
        if (r > 0)
            y += o.gap + (text ? o.captionGap : 0);
        const qreal top = y;
        qreal x = qMax<qreal>(0, o.width - row.width(o.gap)) * o.align;
        for (int i = first; i <= last; ++i) {
            const QSizeF size = row.pictures[size_t(i - first)];
            const qreal takes = row.rooms[size_t(i - first)];
            Cell &cell = layout.cells[size_t(i)];
            // On the row's foot, over its text.
            cell.picture = QRectF(QPointF(x + (takes - size.width()) * o.align, top + row.height - size.height()), size);
            cell.box = cell.picture;
            cell.row = int(r);
            if (texts[size_t(i - first)] > 0)
                cell.caption = QRectF(x, top + row.height, takes, texts[size_t(i - first)]);
            x += takes + o.gap;
        }
        text = under > 0;
        y = top + row.height + under;
        layout.rows.push_back({top, y, first, last});
        before = std::move(row);
    }
    layout.height = y;
    return layout;
}

} // namespace vn::together
