#include "ReadFlow.h"

#include <QScopedValueRollback>
#include <QtGlobal>

#include <algorithm>

namespace vn::md {

namespace {

// A page back that cannot be done from the history looks for its start one
// line at a time; this many lines is more than any screen holds.
constexpr int maxSearchLines = 600;
constexpr size_t maxHistory = 256;

QList<int> twoEachSide(const QList<int> &lineTops)
{
    QList<int> cuts;
    const int n = int(lineTops.size());
    for (int k = 2; n - k >= 2; ++k)
        cuts.push_back(lineTops[k]);
    return cuts;
}

} // namespace

QList<int> paragraphCuts(const QList<int> &lineTops)
{
    return twoEachSide(lineTops);
}

QList<int> codeCuts(const QList<int> &lineTops)
{
    return twoEachSide(lineTops);
}

QList<int> tableCuts(const QList<int> &rowTops, int headerRows)
{
    QList<int> cuts;
    headerRows = qMax(0, headerRows);
    const int body = int(rowTops.size()) - headerRows;
    for (int j = 1; body - j >= 1; ++j)
        cuts.push_back(rowTops[headerRows + j]);
    return cuts;
}

int RowSource::sourceLineAt(int row, int y)
{
    const QList<int> t = lineTops(row);
    const int first = firstLine(row);
    const int last = lastLine(row);
    if (t.size() <= 1 || last <= first)
        return first;
    const int k = qBound(0, int(std::upper_bound(t.begin(), t.end(), y) - t.begin()) - 1, int(t.size()) - 1);
    return first + int(qint64(k) * (last - first + 1) / t.size());
}

int RowSource::yOfLine(int row, int line)
{
    const QList<int> t = lineTops(row);
    const int first = firstLine(row);
    const int last = lastLine(row);
    if (t.size() <= 1 || last <= first)
        return 0;
    const int k = qBound(0, int(qint64(line - first) * t.size() / (last - first + 1)), int(t.size()) - 1);
    return k == 0 ? 0 : t[k];
}

ReadFlow::ReadFlow(RowSource *source)
    : m_source(source)
{
}

void ReadFlow::setGeometry(const Geometry &geometry, std::optional<Position> start)
{
    m_geometry = geometry;
    m_geometry.columns = qMax(1, m_geometry.columns);
    reflow(false, start);
}

void ReadFlow::setKeptLines(int lines)
{
    m_keptLines = qBound(0, lines, maxKeptLines);
}

Position ReadFlow::endOfDocument() const
{
    return {m_source->count(), 0};
}

// The first place at or after position with something to show: past blank
// gap rows, and not past the end.
Position ReadFlow::skipGaps(Position position) const
{
    const int n = m_source->count();
    position.row = qMax(0, position.row);
    position.y = qMax(0, position.y);
    while (position.row < n && m_source->kind(position.row) == RowKind::Gap) {
        ++position.row;
        position.y = 0;
    }
    if (position.row >= n) {
        position.row = n;
        position.y = 0;
    }
    return position;
}

ReadFlow::RowCache &ReadFlow::cachedRow(int row) const
{
    auto it = std::find_if(m_rowCache.begin(), m_rowCache.end(), [row](const RowCache &entry) { return entry.row == row; });
    if (it == m_rowCache.end()) {
        m_rowCache.push_front(RowCache{.row = row});
        if (m_rowCache.size() > 8)
            m_rowCache.pop_back();
    } else {
        m_rowCache.splice(m_rowCache.begin(), m_rowCache, it);
    }
    return m_rowCache.front();
}

// Rows with this many lines or more keep their even lists between reflows.
static constexpr int minEvenLines = 256;

// The tops and cuts of a row of evenly spaced lines, brought up to the
// current height; null if the row is not one.
const ReadFlow::EvenRow *ReadFlow::evenRow(int row, int height) const
{
    const int step = m_source->lineStep(row);
    if (step <= 0 || height < step * minEvenLines)
        return nullptr;
    const int lines = (height + step - 1) / step;
    auto it = std::find_if(m_evenRows.begin(), m_evenRows.end(), [row](const EvenRow &e) { return e.row == row; });
    if (it == m_evenRows.end()) {
        m_evenRows.push_front(EvenRow{.row = row});
        if (m_evenRows.size() > 4)
            m_evenRows.pop_back();
        it = m_evenRows.begin();
    } else {
        m_evenRows.splice(m_evenRows.begin(), m_evenRows, it);
    }
    EvenRow &e = m_evenRows.front();
    if (e.step != step) {
        e.step = step;
        e.lines = 0;
        e.tops.clear();
        e.cuts.clear();
    }
    if (e.lines != lines) {
        e.tops.resize(lines);
        e.cuts.resize(lines - 1);
        for (int i = qMin(e.lines, lines - 1); i < lines; ++i) {
            e.tops[i] = i * step;
            if (i > 0) e.cuts[i - 1] = i * step;
        }
        e.lines = lines;
    }
    return &e;
}

// A row's line tops: sorted, inside the row, and the row's own top first (a
// row can always start at its top, even if text starts lower).
QList<int> ReadFlow::tops(int row) const
{
    if (const EvenRow *even = evenRow(row, m_source->height(row)))
        return even->tops;
    RowCache &entry = cachedRow(row);
    if (entry.hasTops)
        return entry.tops;
    const int h = m_source->height(row);
    QList<int> t = m_source->lineTops(row);
    // Settlement can invalidate this cache on each page of a long row.
    // Already normalized tops need only one pass through the list.
    if (!t.isEmpty() && t.front() == 0 && t.back() < h
        && std::adjacent_find(t.cbegin(), t.cend(), std::greater_equal<int>()) == t.cend()) {
        entry.tops = t;
        entry.hasTops = true;
        return t;
    }
    if (!std::is_sorted(t.cbegin(), t.cend()))
        std::sort(t.begin(), t.end());
    t.erase(std::remove_if(t.begin(), t.end(), [h](int y) { return y <= 0 || y >= h; }), t.end());
    t.erase(std::unique(t.begin(), t.end()), t.end());
    t.prepend(0);
    entry.tops = t;
    entry.hasTops = true;
    return t;
}

// The legal cuts of a row, kept to inside it.
QList<int> ReadFlow::legalCuts(int row, RowKind kind, int h) const
{
    if (kind == RowKind::Unbreakable || kind == RowKind::Picture || kind == RowKind::Gap)
        return {};
    if (const EvenRow *even = evenRow(row, h))
        return even->cuts;
    RowCache &entry = cachedRow(row);
    if (entry.hasCuts)
        return entry.cuts;
    QList<int> cuts = m_source->cuts(row);
    if (!std::is_sorted(cuts.cbegin(), cuts.cend()))
        std::sort(cuts.begin(), cuts.end());
    if (!cuts.isEmpty() && (cuts.front() <= 0 || cuts.back() >= h))
        cuts.erase(std::remove_if(cuts.begin(), cuts.end(), [h](int c) { return c <= 0 || c >= h; }), cuts.end());
    entry.cuts = cuts;
    entry.hasCuts = true;
    return cuts;
}

// The next line top after position, over rows (gap rows have no lines).
std::optional<Position> ReadFlow::nextLine(Position position) const
{
    const int n = m_source->count();
    if (position.row >= n)
        return std::nullopt;
    const QList<int> t = tops(position.row);
    if (const auto it = std::upper_bound(t.begin(), t.end(), position.y); it != t.end())
        return Position{position.row, *it};
    for (int row = position.row + 1; row < n; ++row) {
        if (m_source->kind(row) != RowKind::Gap)
            return Position{row, 0};
    }
    return std::nullopt;
}

std::optional<Position> ReadFlow::prevLine(Position position) const
{
    const int n = m_source->count();
    int row = qMin(position.row, n);
    if (row < n) {
        const QList<int> t = tops(row);
        if (const auto it = std::lower_bound(t.begin(), t.end(), position.y); it != t.begin())
            return Position{row, *(it - 1)};
    }
    for (--row; row >= 0; --row) {
        if (m_source->kind(row) != RowKind::Gap)
            return Position{row, tops(row).back()};
    }
    return std::nullopt;
}

// lines line tops on, or the end of the document.
Position ReadFlow::forward(Position position, int lines) const
{
    for (int i = 0; i < lines; ++i) {
        const auto next = nextLine(position);
        if (!next)
            return endOfDocument();
        position = *next;
    }
    return position;
}

// lines line tops back, or the first line.
Position ReadFlow::back(Position position, int lines) const
{
    for (int i = 0; i < lines; ++i) {
        const auto previous = prevLine(position);
        if (!previous)
            break;
        position = *previous;
    }
    return position;
}

// Whether the line at position (a line top) may be kept for the next page: a
// line of text, as high as a line (not one of a figure, equation, chip or
// short table, which are one "line" tall as themselves, nor a line more than
// a quarter of the column high).
bool ReadFlow::keepable(Position position) const
{
    const RowKind kind = m_source->kind(position.row);
    if (kind == RowKind::Unbreakable || kind == RowKind::Picture || kind == RowKind::Gap)
        return false;
    const QList<int> t = tops(position.row);
    // Not a table's header: the part after it repeats it anyway.
    if (kind == RowKind::Table && t.size() > 1 && position.y < t[1])
        return false;
    const auto next = std::upper_bound(t.begin(), t.end(), position.y);
    const int bottom = next != t.end() ? *next : m_source->height(position.row);
    return (bottom - position.y) * 4 <= qMax(1, m_geometry.height);
}

// Where the lines kept from a page that ends at end start: at most `lines`
// lines back, and not back over a line that is not keepable (so none, if the
// last one is not). `count` is how many lines that is.
Position ReadFlow::keptStart(Position end, int lines, int *count) const
{
    Position start = end;
    int kept = 0;
    for (; kept < lines; ++kept) {
        const auto previous = prevLine(start);
        if (!previous || !keepable(*previous))
            break;
        start = *previous;
    }
    if (count)
        *count = kept;
    return start;
}

int ReadFlow::drawnHeight(const Segment &segment) const
{
    switch (segment.part) {
    case Segment::Part::Row:
        break;
    case Segment::Part::Chip:
        return m_source->chipHeight();
    case Segment::Part::FromNote:
    case Segment::Part::OnNote:
        return m_source->noteHeight();
    case Segment::Part::Footnote:
        return segment.yTo - segment.yFrom;
    }
    if (segment.scaledTo > 0)
        return segment.scaledTo;
    return segment.yTo - segment.yFrom + (segment.repeatHeader ? m_source->headerHeight(segment.row) : 0)
           + segment.glue;
}

namespace {

// The header a table's part from y takes in a column `limit` high: the
// header row, but not for the part that has it already (y == 0), nor if it
// takes more than half the column (the part under it would have little room
// or none: a column for each line of the table).
int repeatedHeader(RowSource *source, int row, RowKind kind, int y, int limit)
{
    if (kind != RowKind::Table || y <= 0)
        return 0;
    const int header = qMax(0, source->headerHeight(row));
    return header <= limit / 2 ? header : 0;
}

// A piece of a row between two cuts has at least 2 lines (table rows) in it:
// the cuts are 2 lines from the row's ends, but a row cut again, in a later
// column, must not leave a line alone either. a is where the piece starts and
// b where it ends; a piece that goes to the row's end is left to the cuts.
// (The source can ask for fewer: RowSource::minPieceLines.)
bool piece2Lines(const QList<int> &tops, int a, int b, int h, int least = 2)
{
    if (b >= h)
        return true;
    const auto lo = std::lower_bound(tops.begin(), tops.end(), a);
    const auto hi = std::lower_bound(tops.begin(), tops.end(), b);
    return hi - lo >= least;
}

} // namespace

Screen ReadFlow::fill(Position start) const
{
    Screen screen;
    screen.columns.resize(m_geometry.columns);
    const int n = m_source->count();
    Position position = skipGaps(start);
    screen.start = position;
    // Pictures moved on, waiting for the top of a column.
    int pending = position.floatRow >= 0 && position.floatRow < n ? position.floatRow : -1;
    position.floatRow = -1;
    for (int c = 0; c < int(screen.columns.size()); ++c) {
        Column &column = screen.columns[c];
        const bool last = c + 1 == int(screen.columns.size());
        column.start = position;
        column.start.floatRow = pending;
        placeCarriedNote(position, column, screen, pending);
        if (pending >= 0) {
            const size_t placed = column.segments.size() + column.bottom.size();
            pending = placePictures(pending, column, c == 0, last, position, screen);
            if (pending >= 0 && column.segments.size() + column.bottom.size() > placed)
                continue; // (The column is theirs.)
            // (None fitted over the rest of a footnote: the text fills the
            // column, and they wait for the next.)
        }
        if (position.row >= n)
            break;
        const bool onScreen = std::any_of(screen.columns.begin(), screen.columns.begin() + c, [this](const Column &col) {
            return std::any_of(col.segments.begin(), col.segments.end(), [this](const Segment &s) {
                return s.part != Segment::Part::Row || m_source->kind(s.row) != RowKind::Gap;
            });
        });
        bool pageBreak = false;
        position = skipGaps(fillColumn(position, column, pending, onScreen, &pageBreak));
        // Stretched only where the column ends because what follows does not
        // fit: not at a forced break, nor where the text ends; nor down onto
        // pictures at its foot, which have no space of their own over them.
        fitColumn(column, !pageBreak && position.row < n && column.bottom.empty());
        if (pageBreak)
            break; // (The columns after it stay empty.)
    }
    screen.end = position;
    screen.end.floatRow = pending;
    screen.atEnd = position.row >= n && pending < 0 && position.noteY < 0;
    screen.atStart = screen.start.floatRow < 0 && (screen.start.row >= n || !prevLine(screen.start));
    return screen;
}

std::pair<int, int> ReadFlow::pictureGroup(int row) const
{
    if (!m_source->groupsPictures())
        return {row, row};
    const int n = m_source->count();
    const auto isPicture = [this](int r) { return m_source->kind(r) == RowKind::Picture; };
    int first = row;
    for (int r = row - 1; r >= 0; --r) {
        if (isPicture(r))
            first = r;
        else if (m_source->kind(r) != RowKind::Gap)
            break;
    }
    int last = row;
    for (int r = row + 1; r < n; ++r) {
        if (isPicture(r))
            last = r;
        else if (m_source->kind(r) != RowKind::Gap)
            break;
    }
    return {first, last};
}

// Pictures move only if each of them, with a note over and under it and
// the footnotes it refers to, fits an empty column: one taller is cut where
// columns end, in its place.
bool ReadFlow::canMove(int row) const
{
    const int limit = qMax(1, m_geometry.height);
    const int notes = 2 * m_source->noteHeight();
    const int last = pictureGroup(row).second;
    const Column empty;
    for (int r = row; r <= last; ++r) {
        if (m_source->kind(r) == RowKind::Picture && m_source->height(r) + notes + pictureNotesHeight(r, empty) > limit)
            return false;
    }
    return true;
}

bool ReadFlow::notePlaced(int note, const Screen &screen) const
{
    if (m_source->footnotePlaced(note))
        return true;
    return std::any_of(screen.columns.begin(), screen.columns.end(), [note](const Column &c) {
        return std::any_of(c.footnotes.begin(), c.footnotes.end(), [note](const Segment &s) { return s.row == note; });
    });
}

QList<int> ReadFlow::pictureNotes(int row, const Screen *screen) const
{
    QList<int> ids = m_source->footnotesIn(row, 0, m_source->height(row));
    if (screen)
        ids.removeIf([&](int id) { return notePlaced(id, *screen); });
    return ids;
}

int ReadFlow::pictureNotesHeight(int row, const Column &column, const Screen *screen) const
{
    const QList<int> ids = pictureNotes(row, screen);
    if (ids.isEmpty())
        return 0;
    int h = column.footnotes.empty() ? m_source->footnoteRule() : 0;
    for (const int id : ids)
        h += m_source->footnoteHeight(id);
    return h;
}

// A picture placed away from its place in the text (moved on, or at the
// foot of a column): its footnotes whole at the foot of the column it is
// in. (They are first referred to by it alone, so they were not placed with
// the text before or after it, whatever the note state says; but the notes
// carried over after a long one may have taken them in with those around
// them: then they are not placed again, nor by those notes after this.)
void ReadFlow::placePictureNotes(int row, Column &column, Position &notes, const Screen &screen) const
{
    const QList<int> ids = pictureNotes(row, &screen);
    if (ids.isEmpty())
        return;
    if (column.footnotes.empty())
        column.footnotesUsed += m_source->footnoteRule();
    for (const int id : ids) {
        const int h = m_source->footnoteHeight(id);
        column.footnotes.push_back({id, 0, h, false, 0, Segment::Part::Footnote});
        column.footnotesUsed += h;
    }
    if (notes.noteY < 0)
        notes.note = qMax(notes.note, ids.constLast() + 1);
}

// Moved pictures at the top of a column, from row on in its group, under a
// note (from the page before if page, else from the column before). Those
// that do not fit wait for the next column, with a note saying so: the row
// returned, or -1 if all are placed.
int ReadFlow::placePictures(int row, Column &column, bool page, bool lastColumn, Position &notes,
                            const Screen &screen) const
{
    const int limit = qMax(1, m_geometry.height);
    const int note = m_source->noteHeight();
    const int last = pictureGroup(row).second;
    // The room the rest of a footnote at the foot leaves: a picture that
    // does not fit in it (and would in a column of its own) waits for the
    // next column, placing nothing here. (It ran off the column.)
    const int room = limit - column.used - column.reserved();
    const auto waits = [&](int need) { return need > room && need <= limit; };
    if (last == row && m_source->place(row) == Place::Bottom) {
        // At the foot of this column, the text above it (its notes under it).
        const int h = m_source->height(row);
        if (waits(h + pictureNotesHeight(row, column, &screen)))
            return row;
        column.bottom.push_back({row, 0, h});
        column.bottomUsed += h;
        placePictureNotes(row, column, notes, screen);
        return -1;
    }
    for (int r = row; r <= last; ++r) {
        if (m_source->kind(r) == RowKind::Picture) {
            if (waits(note + m_source->height(r) + (r < last ? note : 0) + pictureNotesHeight(r, column, &screen)))
                return row;
            break;
        }
    }
    column.segments.push_back({row, 0, 0, false, 0, Segment::Part::FromNote, page});
    column.used += note;
    int r = row;
    bool any = false;
    while (r <= last) {
        // The gap rows before the next picture go with it.
        int next = r;
        int gaps = 0;
        while (next <= last && m_source->kind(next) != RowKind::Picture)
            gaps += m_source->height(next++);
        if (next > last) {
            r = next;
            break;
        }
        if (!any)
            gaps = 0; // (Not at the top of the column.)
        const int h = m_source->height(next);
        const bool more = next < last;
        const int need = gaps + h + (more ? note : 0) + pictureNotesHeight(next, column, &screen);
        if (any && column.used + column.reserved() + need > limit)
            break;
        if (any) {
            for (int g = r; g < next; ++g) {
                column.segments.push_back({g, 0, m_source->height(g)});
                column.used += m_source->height(g);
            }
        }
        column.segments.push_back({next, 0, h});
        column.used += h;
        placePictureNotes(next, column, notes, screen);
        any = true;
        r = next + 1;
    }
    while (r <= last && m_source->kind(r) != RowKind::Picture)
        ++r;
    if (r > last) {
        // All placed: the blank after the group, if it fits, before the text.
        const int n = m_source->count();
        for (int g = last + 1; g < n && m_source->kind(g) == RowKind::Gap; ++g) {
            if (column.used + column.reserved() + m_source->height(g) > limit)
                break;
            column.segments.push_back({g, 0, m_source->height(g)});
            column.used += m_source->height(g);
        }
        return -1;
    }
    column.segments.push_back({r, 0, 0, false, 0, Segment::Part::OnNote, lastColumn});
    column.used += note;
    return r;
}

// The footnotes carried over from the column before, at the top of this
// one's foot: the rest of one, then those waiting after it, in order, as
// much of them as half the column holds (at least a line); the rest carried
// again. Those placed already (with a picture that moved) are passed over,
// and so are those of the pictures that moved on and wait from `pending`:
// they are placed with them, on their page, not before them (and the
// pictures then left them out, placed).
void ReadFlow::placeCarriedNote(Position &position, Column &column, const Screen &screen, int pending) const
{
    QList<int> waiting;
    // (No note carried: nothing to pass over, and the pictures' notes are not
    // looked for, which measures each.)
    if (pending >= 0 && position.noteY >= 0) {
        const int last = pictureGroup(pending).second;
        for (int r = pending; r <= last; ++r) {
            if (m_source->kind(r) == RowKind::Picture)
                waiting += pictureNotes(r, nullptr);
        }
    }
    const auto next = [&position] {
        position.note += 1;
        if (position.note < position.noteEnd) {
            position.noteY = 0;
        } else {
            position.noteY = -1;
            position.noteEnd = 0;
        }
    };
    const auto passPlaced = [&] {
        while (position.noteY == 0 && (notePlaced(position.note, screen) || waiting.contains(position.note)))
            next();
    };
    passPlaced();
    if (position.noteY < 0)
        return;
    const int limit = qMax(1, m_geometry.height);
    const int rule = column.footnotes.empty() ? m_source->footnoteRule() : 0;
    int left = qMax(1, limit / 2 - rule);
    column.footnotesUsed += rule;
    for (bool first = true; position.noteY >= 0 && left > 0; first = false) {
        const int note = position.note;
        const int h = m_source->footnoteHeight(note);
        const int reach = position.noteY + left;
        int to = h;
        if (reach < h) {
            const QList<int> t = m_source->footnoteTops(note);
            const auto it = std::upper_bound(t.begin(), t.end(), reach);
            if (it != t.begin() && *(it - 1) > position.noteY)
                to = *(it - 1);
            else if (first)
                to = qMin(h, reach);
            else
                break; // (Not a line of it: it goes first in the next column.)
        }
        column.footnotes.push_back({note, position.noteY, to, false, 0, Segment::Part::Footnote});
        column.footnotesUsed += to - position.noteY;
        left -= to - position.noteY;
        if (to < h) {
            position.noteY = to;
            break;
        }
        next();
        passPlaced();
    }
}

// Whether `part` (the height a part of a row from yFrom to yTo takes) fits
// `room` with the footnotes it first refers to at the column's foot: all
// whole but the last, which may be cut after a line, its rest carried over.
// With `place` they are added to the column and `notes` (the note state)
// moves on.
bool ReadFlow::fitNotes(int row, int yFrom, int yTo, int part, int room, Column &column, Position &notes,
                        bool place) const
{
    if (part > room)
        return false;
    QList<int> ids = m_source->footnotesIn(row, yFrom, yTo);
    ids.erase(std::remove_if(ids.begin(), ids.end(), [&](int id) { return id < notes.note; }), ids.end());
    if (ids.isEmpty())
        return true;
    if (notes.noteY >= 0)
        return false; // (One goes on still: those after it wait for it.)
    int left = room - part - (column.footnotes.empty() ? m_source->footnoteRule() : 0);
    for (qsizetype i = 0; i + 1 < ids.size(); ++i)
        left -= m_source->footnoteHeight(ids.at(i));
    if (left <= 0)
        return false;
    const int lastNote = ids.constLast();
    const int lastHeight = m_source->footnoteHeight(lastNote);
    int cut = lastHeight;
    if (lastHeight > left) {
        const QList<int> t = m_source->footnoteTops(lastNote);
        const auto it = std::upper_bound(t.begin(), t.end(), left);
        if (it == t.begin() || *(it - 1) <= 0)
            return false; // Not even its first line.
        cut = *(it - 1);
    }
    if (!place)
        return true;
    if (column.footnotes.empty())
        column.footnotesUsed += m_source->footnoteRule();
    for (const int id : std::as_const(ids)) {
        const int to = id == lastNote ? cut : m_source->footnoteHeight(id);
        column.footnotes.push_back({id, 0, to, false, 0, Segment::Part::Footnote});
        column.footnotesUsed += to;
    }
    notes.note = lastNote + (cut >= lastHeight ? 1 : 0);
    notes.noteY = cut >= lastHeight ? -1 : cut;
    return true;
}

// One column from position: whole rows while they fit, else the deepest cut
// that does, else the column ends early; a row taller than an empty column is
// cut where the column ends. Returns where the next column starts.
Position ReadFlow::fillColumn(Position position, Column &column, int &pending, bool onScreen, bool *pageBreak) const
{
    const int n = m_source->count();
    const int limit = qMax(1, m_geometry.height);
    int row = position.row;
    int y = position.y;
    Position notes = position; // The footnotes' state (note, noteY).
    // What the gaps placed so far may give up: room for more (fitColumn
    // takes it from them). Each row is placed only if it fits with that, so
    // the column never holds more than its gaps can make room for.
    int give = columnShrink(column);
    const auto at = [&](int r, int ry) {
        Position p = notes;
        p.row = r;
        p.y = ry;
        p.floatRow = -1;
        return p;
    };
    const auto hasContent = [&] {
        return onScreen || std::any_of(column.segments.begin(), column.segments.end(), [this](const Segment &s) {
                   return s.part != Segment::Part::Row || m_source->kind(s.row) != RowKind::Gap;
               });
    };
    while (row < n) {
        const RowKind kind = m_source->kind(row);
        if (y == 0 && m_source->breaksPageBefore(row) && hasContent()) {
            // A forced break: the screen ends here, the blank before it
            // dropped, and a heading before it stays (it heads nothing).
            *pageBreak = true;
            while (!column.segments.empty() && column.segments.back().part == Segment::Part::Row
                   && m_source->kind(column.segments.back().row) == RowKind::Gap)
                column.segments.pop_back();
            column.used = 0;
            for (const Segment &s : column.segments)
                column.used += drawnHeight(s);
            return at(row, 0);
        }
        if (kind == RowKind::Gap && column.segments.empty()) {
            ++row;
            y = 0;
            continue;
        }
        const int h = m_source->height(row);
        if (y >= h) { // Nothing of it left (or nothing to it).
            ++row;
            y = 0;
            continue;
        }
        // A picture after pictures moved on waits for them: the text stops.
        if (kind == RowKind::Picture && pending >= 0)
            break;
        const int header = repeatedHeader(m_source, row, kind, y, limit);
        const int room = limit - column.used - column.reserved() + give;
        if (kind == RowKind::Picture && y == 0) {
            const Place where = m_source->place(row);
            const bool moves = m_source->movesPictures(row) && m_source->chipHeight() <= room && canMove(row);
            const auto moveOn = [&] {
                // It moves to the next column; a chip here (if the source
                // has one), and what follows it fills the room.
                const int last = pictureGroup(row).second;
                column.segments.push_back({row, 0, 0, false, 0, Segment::Part::Chip});
                column.used += m_source->chipHeight();
                pending = row;
                row = last + 1;
                y = 0;
            };
            if (where == Place::Bottom && pictureGroup(row).second == row) {
                if (h <= room && fitNotes(row, 0, h, h, room, column, notes, true)) {
                    // At this column's foot, the text after it above it (its
                    // notes under it).
                    column.bottom.push_back({row, 0, h});
                    column.bottomUsed += h;
                    ++row;
                    continue;
                }
                if (moves) {
                    moveOn();
                    continue;
                }
            }
            const bool above = std::any_of(column.segments.begin(), column.segments.end(), [this](const Segment &s) {
                return s.part == Segment::Part::Row && m_source->kind(s.row) != RowKind::Gap;
            });
            if (where == Place::Top && above && moves) {
                moveOn();
                continue;
            }
            if (h > room) {
                if (const int shrunk = m_source->shrunkHeight(row, room); shrunk > 0 && shrunk <= room) {
                    // A little smaller, it stays.
                    Segment segment{row, 0, h};
                    segment.scaledTo = shrunk;
                    column.segments.push_back(segment);
                    column.used += shrunk;
                    ++row;
                    continue;
                }
                if (!column.segments.empty() && moves) {
                    moveOn();
                    continue;
                }
            }
        }
        if (fitNotes(row, y, h, h - y + header, room, column, notes, true)) {
            column.segments.push_back({row, y, h, header > 0});
            column.used += h - y + header;
            if (kind == RowKind::Gap)
                give += qBound(0, m_source->gapGlue(row).shrink, h - y);
            ++row;
            y = 0;
            continue;
        }
        const QList<int> cuts = legalCuts(row, kind, h);
        int cut = 0;
        if (!cuts.isEmpty()) {
            const QList<int> t = tops(row);
            const int least = m_source->minPieceLines(row);
            for (auto it = cuts.rbegin(); it != cuts.rend(); ++it) {
                if (*it > y && *it - y + header <= room && piece2Lines(t, y, *it, h, least)
                    && fitNotes(row, y, *it, *it - y + header, room, column, notes, false)) {
                    cut = *it;
                    break;
                }
            }
        }
        if (cut > y) {
            fitNotes(row, y, cut, cut - y + header, room, column, notes, true);
            column.segments.push_back({row, y, cut, header > 0});
            column.used += cut - y + header;
            y = cut;
            break;
        }
        if (column.segments.empty()) {
            // Taller than an empty column, whatever its kind: cut at the
            // deepest line top that fits, or where the column ends.
            const int reach = qMin(h, y + qMax(1, room - header));
            int to = reach;
            if (reach < h) {
                const QList<int> t = tops(row);
                const auto it = std::upper_bound(t.begin(), t.end(), reach);
                // (Not after a table's header alone: something of its body too.)
                const int least = kind == RowKind::Table && y == 0 && t.size() > 1 ? t[1] : y;
                if (it != t.begin() && *(it - 1) > least)
                    to = *(it - 1);
            }
            if (!fitNotes(row, y, to, to - y + header, room, column, notes, true)) {
                // Its notes do not fit with it: they wait, in order (after
                // any still waiting), for the feet of the next columns.
                QList<int> ids = m_source->footnotesIn(row, y, to);
                ids.erase(std::remove_if(ids.begin(), ids.end(), [&](int id) { return id < notes.note; }), ids.end());
                if (!ids.isEmpty()) {
                    const int last = *std::max_element(ids.cbegin(), ids.cend());
                    if (notes.noteY < 0) {
                        notes.note = *std::min_element(ids.cbegin(), ids.cend());
                        notes.noteY = 0;
                    }
                    notes.noteEnd = qMax(notes.noteEnd, qMax(notes.note, last) + 1);
                }
            }
            column.segments.push_back({row, y, to, header > 0});
            column.used += to - y + header;
            if (to >= h) {
                ++row;
                y = 0;
            } else {
                y = to;
            }
        }
        break; // Too tall for what is left: it starts the next column.
    }
    if (row < n)
        trimColumn(column, row, y);
    return at(row, y);
}

namespace {

// `amount` (at most the sum of `most`) spread over parts that take at most
// `most` each, in proportion to those.
std::vector<int> spread(const std::vector<int> &most, int amount)
{
    std::vector<int> parts(most.size(), 0);
    qint64 total = 0;
    for (const int m : most)
        total += m;
    if (total <= 0 || amount <= 0)
        return parts;
    amount = int(qMin<qint64>(amount, total));
    int given = 0;
    for (size_t i = 0; i < most.size(); ++i) {
        parts[i] = int(qint64(amount) * most[i] / total);
        given += parts[i];
    }
    // What rounding down left: one more each to the first that can take it
    // (fewer than the parts that were rounded down, which all can).
    for (size_t i = 0; i < parts.size() && given < amount; ++i) {
        if (parts[i] < most[i]) {
            ++parts[i];
            ++given;
        }
    }
    return parts;
}

} // namespace

int ReadFlow::columnShrink(const Column &column) const
{
    int give = 0;
    for (const Segment &s : column.segments) {
        if (s.part == Segment::Part::Row && m_source->kind(s.row) == RowKind::Gap)
            give += qBound(0, m_source->gapGlue(s.row).shrink, s.yTo - s.yFrom);
    }
    return give;
}

void ReadFlow::fitColumn(Column &column, bool stretch) const
{
    const int limit = qMax(1, m_geometry.height);
    auto &segments = column.segments;
    const auto isGap = [this](const Segment &s) {
        return s.part == Segment::Part::Row && m_source->kind(s.row) == RowKind::Gap;
    };
    // Blank at the foot (where the text ends) is not between two things:
    // it is neither tightened nor spread, and the column ends above it.
    int last = int(segments.size()) - 1;
    int blank = 0;
    while (last >= 0 && isGap(segments[size_t(last)]))
        blank += drawnHeight(segments[size_t(last--)]);
    std::vector<int> gaps;
    for (int i = 0; i < last; ++i) {
        if (isGap(segments[size_t(i)]))
            gaps.push_back(i);
    }
    if (gaps.empty())
        return;
    const int bottom = column.used - blank + column.reserved();
    std::vector<int> most;
    most.reserve(gaps.size());
    int sign = 0;
    int amount = 0;
    if (bottom > limit) {
        sign = -1;
        amount = bottom - limit;
        for (const int i : gaps) {
            const Segment &s = segments[size_t(i)];
            most.push_back(qBound(0, m_source->gapGlue(s.row).shrink, s.yTo - s.yFrom));
        }
    } else if (stretch && bottom < limit) {
        sign = 1;
        amount = limit - bottom;
        qint64 total = 0;
        for (const int i : gaps) {
            most.push_back(qMax(0, m_source->gapGlue(segments[size_t(i)].row).stretch));
            total += most.back();
        }
        if (amount > total)
            return; // More than the gaps may take: short, as it is.
    } else {
        return;
    }
    const std::vector<int> parts = spread(most, amount);
    for (size_t k = 0; k < gaps.size(); ++k) {
        segments[size_t(gaps[k])].glue = sign * parts[k];
        column.used += sign * parts[k];
    }
}

// A heading is not left last in a column (the part it heads goes on in the
// next one), unless it is all the column has. Gap rows at the bottom are
// blank space: they go too. row, y is where the next column starts.
void ReadFlow::trimColumn(Column &column, int &row, int &y) const
{
    auto &segments = column.segments;
    for (;;) {
        int last = int(segments.size()) - 1;
        while (last >= 0 && m_source->kind(segments[last].row) == RowKind::Gap)
            --last;
        if (last < 0)
            break;
        const bool contentBefore = std::any_of(segments.begin(), segments.begin() + last, [this](const Segment &s) {
            return m_source->kind(s.row) != RowKind::Gap;
        });
        if (m_source->kind(segments[last].row) != RowKind::Heading || !contentBefore) {
            segments.resize(last + 1);
            break;
        }
        row = segments[last].row;
        y = segments[last].yFrom;
        segments.resize(last);
    }
    // Pictures at the foot from what goes on in the next column go with it.
    for (auto it = column.bottom.begin(); it != column.bottom.end();) {
        if (it->row >= row) {
            column.bottomUsed -= it->yTo - it->yFrom;
            it = column.bottom.erase(it);
        } else {
            ++it;
        }
    }
    column.used = 0;
    for (const Segment &s : segments)
        column.used += drawnHeight(s);
}

LineRange ReadFlow::lineRange(const Screen &screen) const
{
    const Segment *first = nullptr;
    const Segment *last = nullptr;
    for (const Column &column : screen.columns) {
        for (const Segment &s : column.segments) {
            if (m_source->kind(s.row) == RowKind::Gap || s.part != Segment::Part::Row)
                continue;
            // (In document order: moved pictures come after text that follows them.)
            if (!first || std::pair(s.row, s.yFrom) < std::pair(first->row, first->yFrom))
                first = &s;
            if (!last || std::pair(s.row, s.yTo) > std::pair(last->row, last->yTo))
                last = &s;
        }
    }
    if (!first) {
        const int line = lineOf(screen.start);
        return {line, line};
    }
    LineRange range;
    range.first = m_source->sourceLineAt(first->row, first->yFrom);
    if (last->yTo >= m_source->height(last->row)) {
        range.last = m_source->lastLine(last->row);
    } else {
        // Cut inside the row: the line of the last line top above the cut.
        const auto prior = prevLine({last->row, last->yTo});
        const int y = prior && prior->row == last->row ? qMax(prior->y, last->yFrom) : last->yFrom;
        range.last = m_source->sourceLineAt(last->row, y);
    }
    range.last = qMax(range.first, range.last);
    return range;
}

int ReadFlow::lineOf(Position position) const
{
    const int n = m_source->count();
    if (n == 0)
        return 0;
    if (position.floatRow >= 0 && position.floatRow < n)
        return m_source->firstLine(position.floatRow);
    if (position.row >= n)
        return m_source->lastLine(n - 1);
    return m_source->sourceLineAt(position.row, position.y);
}

Position ReadFlow::positionOfLine(int line) const
{
    const int n = m_source->count();
    if (n == 0)
        return {0, 0};
    const int row = qBound(0, m_source->rowForLine(line), n - 1);
    const int y = qBound(0, m_source->yOfLine(row, line), qMax(0, m_source->height(row) - 1));
    return {row, y};
}

// The kept lines are what the screen shows before until: segments before it
// whole, the one it falls in up to it.
void ReadFlow::markKept(Screen &screen, Position until) const
{
    for (Column &column : screen.columns) {
        for (Segment &s : column.segments) {
            if (s.row < until.row)
                s.keptTo = s.yTo;
            else if (s.row == until.row)
                s.keptTo = qBound(s.yFrom, until.y, s.yTo);
            else
                s.keptTo = 0;
            screen.hasKept = screen.hasKept || s.keptTo > s.yFrom;
        }
    }
}

// The start of the screen whose last column ends at end: the columns filled
// from the right, each from the bottom up, with the same ways of breaking as
// fillColumn (a row cut at the shallowest cut that fits, the headers of a
// table's parts counted). Not the heading rule, and gap rows at the top of a
// column are not skipped: a forward fill from here may end sooner, which
// startingBefore corrects.
Position ReadFlow::backwardStart(Position end) const
{
    const int n = m_source->count();
    if (n == 0)
        return {0, 0};
    const int limit = qMax(1, m_geometry.height);
    int row = end.row;
    int yEnd = end.y;
    if (row >= n) {
        row = n - 1;
        yEnd = m_source->height(row);
    }
    Position start = {row, yEnd};
    for (int c = 0; c < m_geometry.columns; ++c) {
        int used = 0;
        bool any = false;
        while (row >= 0) {
            if (yEnd <= 0) {
                if (--row < 0)
                    break;
                yEnd = m_source->height(row);
                continue;
            }
            const RowKind kind = m_source->kind(row);
            if (kind == RowKind::Gap && !any) { // Blank space at a column's bottom.
                yEnd = 0;
                continue;
            }
            const int room = limit - used;
            if (yEnd <= room) {
                used += yEnd;
                any = true;
                start = {row, 0};
                yEnd = 0;
                continue;
            }
            const int h = m_source->height(row);
            const int header = repeatedHeader(m_source, row, kind, 1, limit); // (A part from a cut repeats it.)
            const QList<int> cuts = legalCuts(row, kind, h);
            const QList<int> t = cuts.isEmpty() ? QList<int>() : tops(row);
            const int least = m_source->minPieceLines(row);
            int cut = -1;
            for (const int c2 : cuts) {
                if (c2 < yEnd && yEnd - c2 + header <= room && piece2Lines(t, c2, yEnd, h, least)) {
                    cut = c2;
                    break;
                }
            }
            if (cut > 0) {
                start = {row, cut};
                yEnd = cut;
            } else if (!any) {
                // Taller than an empty column: its last stretch, from the
                // shallowest line top that fits.
                const int reach = qMax(0, yEnd - qMax(1, limit - header));
                int at = reach;
                const QList<int> lineTops = tops(row);
                const auto it = std::lower_bound(lineTops.begin(), lineTops.end(), reach);
                if (it != lineTops.end() && *it < yEnd)
                    at = *it;
                start = {row, at};
                yEnd = at;
            } else {
                start = {row, yEnd}; // It starts this column's right neighbour.
            }
            break;
        }
        if (row < 0)
            return {0, 0};
    }
    if (start.row < n && start.y >= m_source->height(start.row))
        start = {start.row + 1, 0};
    return start;
}

// The screen before one that starts at limit (or the last screen, with no
// limit) is the one that ends at end: the backward fill gives a start that is
// too early or just right (the rules only ever take room), so it moves on a line
// (or a cut) at a time until a forward fill from it reaches end. That costs a screen of
// rows a try and the tries are few.
Position ReadFlow::startingBefore(Position end, std::optional<Position> limit) const
{
    end = skipGaps(end);
    Position candidate = skipGaps(backwardStart(end)); // Blank rows at its top do not show.
    if (limit && candidate >= *limit)
        candidate = back(*limit, 1);
    for (int i = 0; i < maxSearchLines; ++i) {
        const Screen screen = fill(candidate);
        if (screen.end >= end)
            break;
        // The next line top, or sooner the end of the first part of a row cut
        // in the middle of a line (a figure taller than the column), which is
        // where a page can start as well.
        auto next = nextLine(candidate);
        if (!screen.empty()) {
            const Segment &first = screen.columns[0].segments[0];
            const Position cutEnd{first.row, first.yTo};
            if (first.yTo < m_source->height(first.row) && cutEnd > candidate && (!next || cutEnd < *next))
                next = cutEnd;
        }
        if (!next || (limit && *next >= *limit))
            break;
        candidate = *next;
    }
    return candidate;
}

const Screen &ReadFlow::show(Screen screen)
{
    m_keptUntil.reset();
    m_screen = std::move(screen);
    m_screenKey = m_geometry.key();
    m_hasScreen = true;
    m_startLine = lineOf(m_screen.start);
    return m_screen;
}

void ReadFlow::ensureScreen()
{
    if (!m_hasScreen)
        reflow();
}

void ReadFlow::adjustPositions(const std::function<void(Position &)> &adjust)
{
    m_rowCache.clear(); // Tops and cuts depend on the now-settled row counts.
    adjust(m_screen.start);
    adjust(m_screen.end);
    if (m_keptUntil) adjust(*m_keptUntil);
    for (Step &step : m_history) { adjust(step.from); adjust(step.to); }
}

// Whether nothing shows from position on, though the document has something
// to show: the text got shorter than the place in it.
bool ReadFlow::pastTheText(Position position) const
{
    if (position.floatRow >= 0)
        return false;
    position = skipGaps(position);
    // (A row may have got lower than the place in it.)
    if (position.row < m_source->count() && position.y > 0 && position.y >= m_source->height(position.row))
        position = skipGaps({position.row + 1, 0});
    return position == endOfDocument() && hasText();
}

bool ReadFlow::hasText() const
{
    return skipGaps({0, 0}) != endOfDocument();
}

const Screen &ReadFlow::reflow(bool settled, std::optional<Position> start)
{
    m_rowCache.clear();
    const bool same = m_hasScreen && m_screenKey == m_geometry.key();
    if (!same)
        m_history.clear();
    // The same rows: the same place. Others: the place of the same source line.
    const Position from = start ? *start : same ? m_screen.start : positionOfLine(m_startLine);
    // The place is gone, its line or all from there on: the last screen, not
    // an empty one or the last line alone. (Of an empty text there is none;
    // the place is kept for when the text comes back.)
    const int rows = m_source->count();
    const bool lineGone = !same && !start && rows > 0 && m_startLine > m_source->lastLine(rows - 1);
    if (pastTheText(from) || (lineGone && hasText()))
        return toEnd();
    // A screen made from its end (to the end, a page back) whose estimated
    // heights settled keeps its end; any other reflow keeps its start.
    const bool backward = same && m_screen.backward;
    const Position end = m_screen.end;
    m_screen = fill(backward && settled ? startingBefore(end, std::nullopt) : from);
    m_screen.backward = backward;
    m_screenKey = m_geometry.key();
    m_hasScreen = true;
    if (same && m_keptUntil)
        markKept(m_screen, *m_keptUntil);
    else
        m_keptUntil.reset();
    if ((same || start) && !m_screen.empty())
        m_startLine = lineOf(m_screen.start);
    return m_screen;
}

const Screen &ReadFlow::goTo(Position position)
{
    m_rowCache.clear(); // (The rows may have changed since: a new start.)
    m_history.clear();
    if (pastTheText(position))
        return toEnd();
    return show(fill(position));
}

bool ReadFlow::shows(const Screen &screen, Position place) const
{
    return std::any_of(screen.columns.begin(), screen.columns.end(), [place](const Column &column) {
        return std::any_of(column.segments.begin(), column.segments.end(), [place](const Segment &s) {
            return s.part == Segment::Part::Row && s.row == place.row && s.yFrom <= place.y && place.y < s.yTo;
        });
    });
}

// The one column that ends where this screen starts, worked out as a page back is.
Position ReadFlow::columnBefore()
{
    const QScopedValueRollback one(m_geometry.columns, 1);
    return startingBefore(m_screen.start, m_screen.start);
}

bool ReadFlow::shift(int direction)
{
    ensureScreen();
    if (direction == 0 || (direction > 0 ? m_screen.atEnd : m_screen.atStart))
        return false;
    const Position before = m_screen.start;
    if (m_screen.columns.size() < 2)
        return nudge(direction > 0 ? 1 : -1).start != before;
    if (direction > 0) {
        if (m_screen.columns[1].segments.empty())
            return false;
        goTo(Position(m_screen.columns[1].start));
    } else {
        goTo(columnBefore());
    }
    return m_screen.start != before;
}

const Screen &ReadFlow::showCaret(Position place, CaretMove how)
{
    ensureScreen();
    place.floatRow = -1;
    if (shows(place))
        return m_screen;
    // (One column: moving on by a column would be a page.)
    if (how == CaretMove::Column && m_screen.columns.size() < 2)
        how = CaretMove::Lines;
    const Position start = m_screen.start;
    const auto columnShows = [&](Position from) {
        const QScopedValueRollback one(m_geometry.columns, 1);
        return shows(fill(from), place);
    };
    if (place < start && start.floatRow < 0) {
        const Position back = columnBefore();
        if (columnShows(back)) {
            if (how == CaretMove::Column && goTo(back).start != start && shows(place))
                return m_screen;
            if (how == CaretMove::Page) {
                // The page that ends with the caret's line.
                const auto after = nextLine(place);
                const Position from = startingBefore(after ? *after : endOfDocument(), start);
                if (shows(fill(from), place))
                    return goTo(from);
            }
            return goTo(place);
        }
    } else if (place >= start && !m_screen.atEnd && columnShows(m_screen.end)) {
        if (how == CaretMove::Column) {
            goTo(Position(m_screen.columns[1].start));
            if (shows(place))
                return m_screen;
        } else if (how == CaretMove::Lines) {
            // A line at a time until the caret's line is on the screen. (At
            // most about a column of lines; what is measured is kept.)
            Position from = start.floatRow >= 0 ? Position{start.floatRow, 0} : start;
            for (int i = 0; i < maxSearchLines; ++i) {
                const auto next = nextLine(from);
                if (!next || *next > place)
                    break;
                from = *next;
                if (from > start && shows(fill(from), place))
                    return goTo(from);
            }
        }
        // The page that starts with the caret's line, however little follows.
        return goTo(place);
    }
    goTo(place);
    return m_screen.atEnd ? toEnd() : m_screen; // (Not a screen with its end empty.)
}

const Screen &ReadFlow::showEnd(Position place, CaretMove how)
{
    ensureScreen();
    constexpr int maxMoves = 4;
    for (int i = 0; i < maxMoves && !shows(place) && !m_screen.atEnd; ++i) {
        const Position before = m_screen.start;
        // The first line below the screen (pictures that wait come first).
        const Position next = m_screen.end;
        showCaret(next.floatRow >= 0 ? Position{next.floatRow, 0} : skipGaps(next), how);
        if (m_screen.start == before)
            break;
    }
    if (shows(place))
        return m_screen;
    // With a screenful of blank lines after it: the screen that ends with it.
    if (toEnd(); !shows(place)) {
        const auto after = nextLine(place);
        goTo(startingBefore(after ? *after : endOfDocument(), std::nullopt));
    }
    return m_screen;
}

const Screen &ReadFlow::goToLine(int line)
{
    return goTo(positionOfLine(line));
}

const Screen &ReadFlow::toStart()
{
    return goTo({0, 0});
}

const Screen &ReadFlow::toEnd()
{
    m_history.clear();
    if (m_source->count() == 0)
        return show(fill({0, 0}));
    Screen screen = fill(startingBefore(endOfDocument(), std::nullopt));
    screen.backward = true;
    return show(std::move(screen));
}

const Screen &ReadFlow::pageForward()
{
    ensureScreen();
    if (m_screen.atEnd)
        return m_screen;
    // The next page starts N lines before this one ended (not before this one
    // started: a page always moves on). With fewer lines kept if the page
    // would end where this one did: a heading and what it heads can push the
    // kept lines and the heading back to the same place.
    // Only lines of text are kept (see keepable): after a figure, none of it.
    const Position oldEnd = m_screen.end;
    Position start = oldEnd;
    Screen next;
    int available = 0;
    // (Not when it starts with pictures moved on: they come first.)
    if (oldEnd.floatRow < 0)
        keptStart(oldEnd, m_keptLines, &available);
    for (int kept = available; kept >= 0; --kept) {
        start = keptStart(oldEnd, kept);
        if (kept > 0 && start <= m_screen.start)
            continue;
        next = fill(start);
        if (next.end > oldEnd)
            break;
    }
    Step step{m_geometry.key(), m_screen.start, start};
    const bool kept = start < oldEnd;
    if (kept)
        markKept(next, oldEnd);
    show(std::move(next));
    if (kept)
        m_keptUntil = oldEnd;
    m_history.push_back(step);
    if (m_history.size() > maxHistory)
        m_history.erase(m_history.begin());
    return m_screen;
}

const Screen &ReadFlow::pageBack()
{
    ensureScreen();
    if (m_screen.atStart)
        return m_screen;
    // Where the turn forward came from, if it is still this layout and this
    // screen; otherwise work it out (and what is remembered is stale).
    if (!m_history.empty() && m_history.back().key == m_geometry.key() && m_history.back().to == m_screen.start) {
        const Position from = m_history.back().from;
        m_history.pop_back();
        return show(fill(from));
    }
    m_history.clear();
    // A forward page turn from the screen before this one starts the lines
    // it keeps before it ends, so it ends that many lines past this one's
    // start: the most (up to N) that are keepable lines and that it would
    // keep from just there.
    Position end = m_screen.start;
    for (int kept = m_keptLines; kept > 0; --kept) {
        const Position candidate = forward(m_screen.start, kept);
        int count = 0;
        const Position start = keptStart(candidate, m_keptLines, &count);
        if (count == kept && start == m_screen.start) {
            end = candidate;
            break;
        }
    }
    Screen screen = fill(startingBefore(end, m_screen.start));
    screen.backward = true;
    return show(std::move(screen));
}

const Screen &ReadFlow::nudge(int lines)
{
    ensureScreen();
    Position start = m_screen.start;
    if (start.floatRow >= 0) // (From the pictures, in their place.)
        start = {start.floatRow, 0};
    for (; lines > 0 && !m_screen.atEnd; --lines) {
        // Not past the last line: the screen would empty out.
        const auto next = nextLine(start);
        if (!next)
            break;
        start = *next;
        if (fill(start).atEnd)
            break;
    }
    for (; lines < 0; ++lines) {
        const auto previous = prevLine(start);
        if (!previous)
            break;
        start = *previous;
    }
    if (start == m_screen.start)
        return m_screen;
    return goTo(start);
}

} // namespace vn::md
