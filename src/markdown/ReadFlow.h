// The flow of read mode: which part of the document each column of a screen
// shows, and how a page turn, a nudge of one line or a change of layout moves
// from one screen to the next. No widgets here: the rows come from a
// RowSource (the visual view implements it) and everything is in pixels from
// the top of a row, so the rules can be tested with made-up heights.
//
// A document is a list of rows (a block, one item of a long list, a part of
// a long code block, a blank-line gap). Heights are costly (a row is rendered
// when its height is first asked for), so every operation here reads about
// one screen of rows around its position and never walks the document; the
// one place that could, the jump to the end, works backwards from the last
// row (see ReadFlow::toEnd).
#pragma once

#include <QList>

#include <compare>
#include <functional>
#include <optional>
#include <list>
#include <vector>

namespace vn::md {

enum class RowKind {
    Normal,
    Heading,     // Never ends a column on its own.
    Gap,         // Blank lines between blocks; skipped at the top of a column.
    Table,       // Breaks between body rows only; the continued part repeats the header.
    Unbreakable, // Equations, chips, short tables: only cut when taller than a column.
    // A picture or diagram: in one piece. One that does not fit the room
    // left in a column moves to the top of the next one and the text after it
    // fills the room; a chip stays where it was (see ReadFlow::fill). Pictures
    // with only gap rows between them are a group and move together.
    Picture,
};

// Where a picture goes on its page (printing; read mode keeps each in its
// place): in its place in the text (moving on to the next column only if it
// does not fit there), at the top of a column (the next one, if this one has
// something above already) or at the bottom of one (this one if it fits
// with the text before it, else the next), the text after it filling the
// room above.
enum class Place { InText, Top, Bottom };

// Flexible space, as TeX's glue: how much a gap row may grow (stretch) or
// give up (shrink) so that a column is filled to its foot or takes one more
// block (printing: RowSource::gapGlue). In pixels; read mode has none.
struct Glue
{
    int stretch = 0;
    int shrink = 0;
};

// Where a screen starts, or ends: a row and a place in it, in pixels from the
// row's top, normally the top of a visual line. {count, 0} is the end of the
// document.
struct Position
{
    int row = 0;
    int y = 0;
    // Pictures that moved on from the page before: the screen starts with
    // them, from this row to the end of its group, then goes on from row, y.
    // -1: none.
    int floatRow = -1;
    // Footnotes at the foot of columns (RowSource::footnotesIn): those
    // before `note` are placed; noteY >= 0: the rest of `note`, from noteY,
    // goes at the foot of the next column first, then the notes after it up
    // to noteEnd (not included), in order (0 with noteY -1).
    int note = 0;
    int noteY = -1;
    int noteEnd = 0;
    friend auto operator<=>(const Position &, const Position &) = default;
};

// What the flow reads. The view implements this; heights and cuts may be
// worked out on demand, so nothing here is const. Row numbers are valid for
// one revision of the rows (Geometry::revision); source lines survive it.
class RowSource
{
public:
    virtual ~RowSource() = default;

    virtual int count() = 0;
    // Height at the current column width.
    virtual int height(int row) = 0;
    // The first and last source line (0-based) the row shows.
    virtual int firstLine(int row) = 0;
    virtual int lastLine(int row) = 0;
    // The row that shows a source line (the nearest, if no row does).
    virtual int rowForLine(int line) = 0;

    virtual RowKind kind(int row) { return RowKind::Normal; }
    // Legal places to break the row, sorted, from its top. Empty: in one
    // piece. See paragraphCuts, codeCuts and tableCuts for the rules.
    virtual QList<int> cuts(int row) { Q_UNUSED(row); return {}; }
    // The top of each visual line, sorted (a table: each row). Used to nudge by
    // a line, to keep lines on a page turn, and to cut a row that is too tall.
    virtual QList<int> lineTops(int row) { Q_UNUSED(row); return {0}; }
    // A row with very many evenly spaced lines (a long source line) says the
    // spacing: its lineTops are 0, step, 2*step, ... below its height and its
    // cuts the same without 0. Then the flow keeps those lists across a change
    // of height instead of building them again (0: not such a row).
    virtual int lineStep(int row) { Q_UNUSED(row); return 0; }
    // A table's header row, repeated where the table continues in a column.
    virtual int headerHeight(int row) { Q_UNUSED(row); return 0; }
    // The fewest lines a piece of a row cut twice may have (a row cut in
    // more than one column). 2 for text, so no line is left alone; a source
    // whose cuts are every line (code in columns) says 1.
    virtual int minPieceLines(int row) { Q_UNUSED(row); return 2; }
    // The chip left where pictures that moved were, and a note over or under
    // pictures that moved ("from the previous column", "continues on the next
    // page"). A chip height of 0: pictures do not move.
    virtual int chipHeight() { return 0; }
    virtual int noteHeight() { return 0; }
    // A forced page break before the row (printing: a new page before each
    // top heading, or at each thematic break): the screen ends before it,
    // its other columns left empty, unless nothing is on the screen yet.
    // Then the row starts the next screen. Read mode has none.
    virtual bool breaksPageBefore(int row) { Q_UNUSED(row); return false; }
    // The glue of a gap row (asked of Gap rows only): the space between two
    // blocks may give up some of itself so that what follows stays in the
    // column (at most `shrink`, never more than the row's height), and, in
    // a column that ends because what follows does not fit, grow to bring
    // the column's last line to its foot (at most `stretch`, else it stays
    // short). None: the rows are as high as they are (read mode).
    virtual Glue gapGlue(int row) { Q_UNUSED(row); return {}; }

    // Printing's figures. Whether a picture that does not fit the room left
    // moves on to the top of the next column while the text after it fills
    // the room (read mode: when it leaves a chip; printing: without chip or
    // notes, both 0 high).
    virtual bool movesPictures(int row) { Q_UNUSED(row); return chipHeight() > 0; }
    // Pictures with only gap rows between them move together.
    virtual bool groupsPictures() { return true; }
    virtual Place place(int row) { Q_UNUSED(row); return Place::InText; }
    // A picture in its place that does not fit the room left may be drawn
    // smaller to stay: the height it can be drawn at within `room`, else 0.
    // The segment then has scaledTo set.
    virtual int shrunkHeight(int row, int room) { Q_UNUSED(row); Q_UNUSED(room); return 0; }
    // Footnotes at the foot of the column where they are first referred to.
    // Notes are numbered from 0 in the order of those first references; the
    // ones first referred to from yFrom (included) to yTo (not) of a row, in
    // order. Their heights, the tops of their lines (to carry the rest of one
    // over to the next column), and the room the rule above them takes.
    virtual QList<int> footnotesIn(int row, int yFrom, int yTo)
    {
        Q_UNUSED(row); Q_UNUSED(yFrom); Q_UNUSED(yTo);
        return {};
    }
    virtual int footnoteHeight(int note) { Q_UNUSED(note); return 0; }
    virtual QList<int> footnoteTops(int note) { Q_UNUSED(note); return {0}; }
    virtual int footnoteRule() { return 0; }
    // A note some of which is on the pages before (a source that fills
    // pages one after another): placed out of order, with a picture that
    // moved, or by the notes carried over, it is not placed again.
    virtual bool footnotePlaced(int note) { Q_UNUSED(note); return false; }

    // The source line shown at a place in a row, and the place that shows a
    // source line. The defaults spread the row's source lines evenly over its
    // visual lines (exact for code, where each source line is one); a source
    // that knows better overrides them.
    virtual int sourceLineAt(int row, int y);
    virtual int yOfLine(int row, int line);
};

// Break rules the renderer applies when it builds a row's cuts.
// Cut after line k of n only if k >= 2 and n - k >= 2. lineTops are the tops
// of the n lines; the cuts are the tops of the line after the cut.
QList<int> paragraphCuts(const QList<int> &lineTops);
// Code: at least 2 lines each side as well.
QList<int> codeCuts(const QList<int> &lineTops);
// Between body rows, at least 1 body row each side (the renderer adds cuts
// between the lines of a tall row). rowTops are the tops
// of every row, the header rows (headerRows of them) first.
QList<int> tableCuts(const QList<int> &rowTops, int headerRows = 1);

// What the view does when the caret goes past the end of the last column (and,
// mirrored, past the start of the first): the text moves on by one column, by
// as few lines as show the caret, or to the page that starts with the caret's
// line (going up, that ends with it).
enum class CaretMove { Column, Lines, Page };

// The input of a layout. The column width is already in the row heights;
// width and revision are here to tell when a remembered position (a row
// number) no longer means what it did.
struct Geometry
{
    int columns = 1;
    int height = 0; // Of a column.
    int width = 0;  // Of a column.
    int gap = 0;    // Between columns; the view places them, the flow does not use it.
    int revision = 0; // Of the rows.

    struct Key
    {
        int columns, height, width, revision;
        friend bool operator==(const Key &, const Key &) = default;
    };
    Key key() const { return {columns, height, width, revision}; }
};

// A part of a row in a column: from yFrom to yTo of the row. Or one of the
// things moved pictures add (part not Row): no part of a row, as high as
// RowSource::chipHeight or noteHeight says.
struct Segment
{
    enum class Part {
        Row,
        Chip,     // Where pictures were: row is the first of them, to the end of its group.
        FromNote, // Over moved pictures: row is the first shown here.
        OnNote,   // Under them, more to come: row is the next.
        Footnote, // At the foot of the column: row is the note (RowSource::footnotesIn).
    };
    int row = 0;
    int yFrom = 0;
    int yTo = 0;
    // The table's header row goes above this part (it continues a table).
    // Its height counts against the column.
    bool repeatHeader = false;
    // From yFrom to keptTo is lines kept from the previous page, to be greyed.
    // keptTo <= yFrom: none.
    int keptTo = 0;
    Part part = Part::Row;
    // A note: of the page before or after (else of the column).
    bool page = false;
    // A picture drawn smaller to stay in its place (RowSource::shrunkHeight):
    // the height it takes (yFrom and yTo are the whole row). 0: as it is.
    int scaledTo = 0;
    // A gap row's part: the space added to it (taken from it, if negative)
    // to fit the column (RowSource::gapGlue), in drawnHeight.
    int glue = 0;
};

struct Column
{
    // Where it starts: a fill from here shows this column first, the pictures
    // that moved to its top included.
    Position start;
    std::vector<Segment> segments;
    int used = 0; // Height taken, headers included (not the foot's).
    // At the bottom of the column, in this order: pictures placed at the
    // bottom (Place::Bottom), then footnotes under a rule.
    std::vector<Segment> bottom;
    std::vector<Segment> footnotes;
    int bottomUsed = 0;
    int footnotesUsed = 0; // With the rule.
    int reserved() const { return bottomUsed + footnotesUsed; }
};

struct Screen
{
    std::vector<Column> columns; // Always as many as the geometry has.
    Position start;              // The first place shown (gap rows skipped).
    Position end;                // The place the next column would start at.
    bool atStart = true;         // Nothing before start.
    bool atEnd = true;           // Nothing from end on.
    bool backward = false;      // Refill from the end after estimated heights settle.
    bool hasKept = false;        // Some segment has kept lines.

    bool empty() const { return columns.empty() || columns.front().segments.empty(); }
};

// Source lines on a screen, 0-based and inclusive.
struct LineRange
{
    int first = 0;
    int last = 0;
};

class ReadFlow
{
public:
    static constexpr int maxKeptLines = 5;

    explicit ReadFlow(RowSource *source);

    // The layout. A different layout (or revision) keeps the first source
    // line on screen and fills again from it, and forgets the page history.
    // With `start` (a place in the rows as they are now) it fills from there
    // instead: an edit renumbered the rows, and the caller knows where the
    // place shown went.
    void setGeometry(const Geometry &geometry, std::optional<Position> start = std::nullopt);
    const Geometry &geometry() const { return m_geometry; }
    // Lines of the previous page that stay at the top of the next, 0 to 5.
    void setKeptLines(int lines);
    int keptLines() const { return m_keptLines; }

    // The screen from start, as the rules make it. Changes nothing here.
    Screen fill(Position start) const;

    // The current screen. Empty until the first move or reflow().
    const Screen &screen() const { return m_screen; }
    // The first source line on screen: what survives a change of layout.
    int startLine() const { return m_startLine; }
    LineRange lineRange(const Screen &screen) const;
    LineRange lineRange() const { return lineRange(m_screen); }

    // Fills again after the rows changed under the same geometry (a render
    // finished, an edit): from the same place if the revision is the same, else
    // from the same source line. Lines kept by the page turn that made the
    // screen stay marked when it is filled from the same place. settled: the
    // rows changed only as estimated heights of long lines settled; a screen
    // made from its end (to the end, a page back) is then filled back from
    // its end, so what was at the bottom stays there.
    const Screen &reflow(bool settled = false) { return reflow(settled, std::nullopt); }
    // Forgets what it keeps of rows (their line tops and cuts): some were
    // made again (printing), without a fill.
    void forgetRows()
    {
        m_rowCache.clear();
        m_evenRows.clear();
    }
    // Geometry stayed the same, but lazy measurement moved places within rows.
    void adjustPositions(const std::function<void(Position &)> &adjust);
    // The moves. Each returns the screen it shows; one that cannot move (page
    // forward at the end) shows the same screen again.
    // Keeps the last N lines, marked kept: lines of text only, so none of a
    // figure, equation, chip or other block that cannot be cut, or of a line
    // taller than a quarter of the column.
    const Screen &pageForward();
    const Screen &pageBack();
    const Screen &nudge(int lines); // Negative: up. Clears the kept lines.
    const Screen &toStart();
    // The last screen. Fills backwards from the last row, so only about a
    // screen of rows is measured however long the document is.
    const Screen &toEnd();
    const Screen &goToLine(int line);
    const Screen &goTo(Position position);
    // Column 2 comes to column 1's place (1), or a column comes in before
    // column 1 (-1); with one column, a line. False if there is nothing that way.
    bool shift(int direction);
    // Whether the screen shows the line at `place` (a line top).
    bool shows(Position place) const { return shows(m_screen, place); }
    // Shows the line at `place`, which the caret went to: as `how` says if it
    // is within a column of the screen; from farther away, the screen that
    // starts with it (the last screen, if that one ends the text).
    const Screen &showCaret(Position place, CaretMove how);
    // Text came in after what was the end: moves on until its last line, at
    // `place`, shows, as typing the new lines would (showCaret); the last
    // screen, if they are many.
    const Screen &showEnd(Position place, CaretMove how);

    // Source line <-> place. Survives reflow because lines do.
    int lineOf(Position position) const;
    Position positionOfLine(int line) const;
    // Height a segment takes in its column.
    int drawnHeight(const Segment &segment) const;
    // The group of pictures a picture row is in: its first and last rows.
    std::pair<int, int> pictureGroup(int row) const;

    // Page turns remembered for going back.
    int historySize() const { return int(m_history.size()); }

private:
    struct Step
    {
        Geometry::Key key;
        Position from; // The screen that was left...
        Position to;   // ...and the start of the one turned to.
    };

    Position endOfDocument() const;
    Position skipGaps(Position position) const;
    bool pastTheText(Position position) const;
    bool hasText() const;
    QList<int> tops(int row) const;
    QList<int> legalCuts(int row, RowKind kind, int height) const;
    struct RowCache {
        int row;
        QList<int> tops, cuts;
        bool hasTops = false, hasCuts = false;
    };
    RowCache &cachedRow(int row) const;
    // The lists of rows with evenly spaced lines (see RowSource::lineStep): kept
    // as long as the spacing holds and resized when the height changes, so they
    // outlive reflow() and a long row settling.
    struct EvenRow {
        int row = -1, step = 0, lines = 0;
        QList<int> tops, cuts;
    };
    mutable std::list<EvenRow> m_evenRows;
    const EvenRow *evenRow(int row, int height) const;
    mutable std::list<RowCache> m_rowCache;
    std::optional<Position> nextLine(Position position) const;
    std::optional<Position> prevLine(Position position) const;
    Position forward(Position position, int lines) const;
    Position back(Position position, int lines) const;
    bool keepable(Position position) const;
    Position keptStart(Position end, int lines, int *count = nullptr) const;

    // *pageBreak: the column ended at a forced break (RowSource::breaksPageBefore);
    // `onScreen`: something is on the screen in the columns before.
    Position fillColumn(Position position, Column &column, int &pending, bool onScreen, bool *pageBreak) const;
    // Footnotes: the carried part of one at the top of a column's foot (but
    // those of the pictures waiting from `pending`, -1 if none), and
    // whether a part of a row fits `room` with the notes it first refers to
    // (placing them if `place`; the last may be cut, the rest of it carried).
    void placeCarriedNote(Position &position, Column &column, const Screen &screen, int pending) const;
    bool fitNotes(int row, int yFrom, int yTo, int part, int room, Column &column, Position &notes, bool place) const;
    // `notes`: the footnotes' state, which a moved picture's notes (placed
    // with it, whole) move on.
    int placePictures(int row, Column &column, bool page, bool lastColumn, Position &notes, const Screen &screen) const;
    bool canMove(int row) const;
    // A picture's footnotes (all it first refers to, but those placed
    // already: footnotePlaced, or on `screen`), whole: their height with the
    // rule if `column` has none yet; and placing them.
    QList<int> pictureNotes(int row, const Screen *screen) const;
    int pictureNotesHeight(int row, const Column &column, const Screen *screen = nullptr) const;
    void placePictureNotes(int row, Column &column, Position &notes, const Screen &screen) const;
    // Whether some of a note is on the pages before or on `screen`.
    bool notePlaced(int note, const Screen &screen) const;
    void trimColumn(Column &column, int &row, int &y) const;
    // What the gaps in a column may give up (RowSource::gapGlue), and the
    // glue that fits the column: its gaps tightened if it holds more than
    // its height, else (if `stretch`) spread to bring its last line to the
    // foot when they can.
    int columnShrink(const Column &column) const;
    void fitColumn(Column &column, bool stretch) const;
    Position startingBefore(Position end, std::optional<Position> limit) const;
    Position backwardStart(Position end) const;
    void markKept(Screen &screen, Position until) const;

    bool shows(const Screen &screen, Position place) const;
    // The start of the screen a column before this one.
    Position columnBefore();
    const Screen &reflow(bool settled, std::optional<Position> start);
    const Screen &show(Screen screen);
    void ensureScreen();

    RowSource *m_source;
    Geometry m_geometry;
    int m_keptLines = 2;
    Screen m_screen;
    Geometry::Key m_screenKey{};
    bool m_hasScreen = false;
    int m_startLine = 0;
    std::vector<Step> m_history;
    // The end of the page turned from, while the screen is the one a page
    // turn made (its kept lines are those before it).
    std::optional<Position> m_keptUntil;
};

} // namespace vn::md
