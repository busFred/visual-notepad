// The flow of read mode (markdown/ReadFlow): filling columns, the break rules,
// page turns and nudges, and keeping the place across a change of layout,
// against a made-up row source with plain heights (a line is 10 pixels).
#include "markdown/ReadFlow.h"

#include <QSet>
#include <QTest>

#include <algorithm>

using namespace vn::md;

namespace {

constexpr int lineHeight = 10;

QList<int> topsOf(int lines)
{
    QList<int> tops;
    for (int i = 0; i < lines; ++i)
        tops.push_back(i * lineHeight);
    return tops;
}

struct FakeRow
{
    RowKind kind = RowKind::Normal;
    int height = 0;
    QList<int> tops{0};
    QList<int> cuts;
    int first = 0;
    int last = 0;
    int header = 0;
};

// Rows with made-up heights. Source lines count up from 0 over the rows.
class FakeSource : public RowSource
{
public:
    std::vector<FakeRow> rows;
    QSet<int> touched; // Rows whose height, cuts or lines were asked for.

    int count() override { return int(rows.size()); }
    int height(int row) override { touched.insert(row); return rows[row].height; }
    int firstLine(int row) override { return rows[row].first; }
    int lastLine(int row) override { return rows[row].last; }
    int rowForLine(int line) override
    {
        const auto it = std::upper_bound(rows.begin(), rows.end(), line,
                                         [](int l, const FakeRow &r) { return l < r.first; });
        return it == rows.begin() ? 0 : int(it - rows.begin()) - 1;
    }
    RowKind kind(int row) override { touched.insert(row); return rows[row].kind; }
    QList<int> cuts(int row) override { touched.insert(row); return rows[row].cuts; }
    QList<int> lineTops(int row) override { touched.insert(row); return rows[row].tops; }
    int headerHeight(int row) override { return rows[row].header; }
    // As the visual view: a table's part may be one row.
    int minPieceLines(int row) override { return rows[row].kind == RowKind::Table ? 1 : 2; }
    int chip = 0; // Pictures move if set (the chip's height; notes are as high).
    int chipHeight() override { return chip; }
    int noteHeight() override { return chip; }
    QSet<int> breaks; // Rows with a forced page break before them.
    bool breaksPageBefore(int row) override { return breaks.contains(row); }

    int nextLine() const { return rows.empty() ? 0 : rows.back().last + 1; }

    // A paragraph of visual lines, showing sourceLines source lines.
    int para(int lines, int sourceLines = 0)
    {
        FakeRow r;
        r.height = lines * lineHeight;
        r.tops = topsOf(lines);
        r.cuts = paragraphCuts(r.tops);
        return add(r, sourceLines ? sourceLines : lines);
    }
    int heading() { return plain(RowKind::Heading, 2 * lineHeight, 1); }
    int gap(int height = 5) { return plain(RowKind::Gap, height, 1); }
    int figure(int height, QList<int> tops = {0}) { return plain(RowKind::Unbreakable, height, 1, tops); }
    int picture(int height) { return plain(RowKind::Picture, height, 1); }
    // A block of ordinary rows that is one line of the flow, whatever its height.
    int block(int height) { return plain(RowKind::Normal, height, 1); }
    // A table: a header row of headerHeight and body rows of one line.
    int table(int body, int headerHeight = 2 * lineHeight)
    {
        FakeRow r;
        r.kind = RowKind::Table;
        r.header = headerHeight;
        r.tops = {0};
        for (int i = 0; i < body; ++i)
            r.tops.push_back(headerHeight + i * lineHeight);
        r.height = headerHeight + body * lineHeight;
        r.cuts = tableCuts(r.tops, 1);
        return add(r, body + 2);
    }
    // n rows of one line each: a row is a line.
    void singles(int n)
    {
        for (int i = 0; i < n; ++i)
            plain(RowKind::Normal, lineHeight, 1);
    }

private:
    int plain(RowKind kind, int height, int sourceLines, QList<int> tops = {0})
    {
        FakeRow r;
        r.kind = kind;
        r.height = height;
        r.tops = tops;
        return add(r, sourceLines);
    }
    int add(FakeRow r, int sourceLines)
    {
        r.first = nextLine();
        r.last = r.first + sourceLines - 1;
        rows.push_back(r);
        return int(rows.size()) - 1;
    }
};

Geometry geo(int columns, int height, int width = 100, int revision = 0)
{
    Geometry g;
    g.columns = columns;
    g.height = height;
    g.width = width;
    g.gap = 10;
    g.revision = revision;
    return g;
}

// A screen as text: the rows in each column ("3" whole, "3[0-70]" a part, "h3[100-140]"
// a part under the table's repeated header), columns apart by " | ".
QString describe(const Screen &screen, FakeSource &source)
{
    QStringList columns;
    for (const Column &column : screen.columns) {
        QStringList parts;
        for (const Segment &s : column.segments) {
            // Moved pictures: c chip, f (F: of the page) note over them, o (O) under.
            if (s.part != Segment::Part::Row) {
                const char *mark = s.part == Segment::Part::Chip ? "c" : s.part == Segment::Part::FromNote ? (s.page ? "F" : "f")
                                                                                                         : (s.page ? "O" : "o");
                parts.push_back(QLatin1String(mark) + QString::number(s.row));
                continue;
            }
            QString text = QString::number(s.row);
            if (s.yFrom != 0 || s.yTo != source.rows[s.row].height)
                text += QStringLiteral("[%1-%2]").arg(s.yFrom).arg(s.yTo);
            if (s.repeatHeader)
                text.prepend('h');
            if (s.scaledTo > 0) // Drawn smaller, to this height.
                text += QStringLiteral("~%1").arg(s.scaledTo);
            parts.push_back(text);
        }
        // The foot: pictures placed at the bottom (b), footnotes (n).
        for (const Segment &s : column.bottom)
            parts.push_back(QStringLiteral("b%1").arg(s.row));
        for (const Segment &s : column.footnotes)
            parts.push_back(QStringLiteral("n%1[%2-%3]").arg(s.row).arg(s.yFrom).arg(s.yTo));
        if (!parts.isEmpty())
            columns.push_back(parts.join(' '));
    }
    return columns.join(QStringLiteral(" | "));
}

// As printing reads its rows: pictures move without chips and alone, some
// are placed at the top or bottom, some may be drawn smaller to stay, and
// footnotes go at the foot of the column.
class PrintSource : public FakeSource
{
public:
    QHash<int, Place> places;
    bool shrinks = false; // Up to 15% smaller
    struct Ref
    {
        int row, y, note;
    };
    QList<Ref> refs;
    QList<int> notes; // Heights; lines of 10
    int rule = 5;

    bool movesPictures(int) override { return true; }
    bool groupsPictures() override { return false; }
    Place place(int row) override { return places.value(row, Place::InText); }
    int shrunkHeight(int row, int room) override
    {
        return shrinks && room * 100 >= rows[row].height * 85 ? room : 0;
    }
    QList<int> footnotesIn(int row, int yFrom, int yTo) override
    {
        QList<int> found;
        for (const Ref &r : std::as_const(refs)) {
            if (r.row == row && r.y >= yFrom && r.y < yTo)
                found.append(r.note);
        }
        return found;
    }
    int footnoteHeight(int note) override { return notes.value(note); }
    QList<int> footnoteTops(int note) override { return topsOf(notes.value(note) / lineHeight); }
    int footnoteRule() override { return rule; }
    // On the screens before (as printing fills pages one after another).
    QSet<int> placedNotes;
    bool footnotePlaced(int note) override { return placedNotes.contains(note); }
};

// As printing fitting pages like LaTeX: every gap row has the same glue.
class GlueSource : public PrintSource
{
public:
    Glue glue;
    Glue gapGlue(int) override { return glue; }
};

// The tops of a column's rows, as drawn (glue included), and its gaps' glue.
QList<int> drawnTops(const ReadFlow &flow, const Column &column)
{
    QList<int> tops;
    int y = 0;
    for (const Segment &s : column.segments) {
        tops.append(y);
        y += flow.drawnHeight(s);
    }
    tops.append(y); // (Where the column ends.)
    return tops;
}

QList<int> glueOf(const Column &column)
{
    QList<int> glue;
    for (const Segment &s : column.segments)
        glue.append(s.glue);
    return glue;
}

} // namespace

class TestReadFlow : public QObject
{
    Q_OBJECT

private slots:
    void wholeRowsFill();
    void adjustPositionsKeepsPlaces();
    void adjustPositionsInvalidatesRowCache();
    void backwardScreenKeepsEndAfterAdjustment();
    void reflowAfterBackwardMoveKeepsStart();
    void cutAtDeepestFit();
    void unbreakableTallerThanColumn();
    void unbreakableMovesToNextColumn();
    void headingNotStranded();
    void forcedPageBreaks();
    void gapSkippedAtTop();
    void paragraphCutRule();
    void codeCutRule();
    void onePieceLinesForEveryLineCuts();
    void tableCutRule();
    void tableHeaderRepeats();
    void tallTableHeaderNotRepeated();
    void tableCutsKeepOneRowEachSide();
    void tallTableRowBreaksBetweenItsLines();
    void pictureMovesToTheNextColumn();
    void pictureGroupMovesTogether();
    void secondPictureWaitsForTheFirst();
    void picturesStayWithoutChips();
    void printPicturesMoveAlone();
    void printPictureShrinksToStay();
    void printPictureAtTheTop();
    void printPictureAtTheBottom();
    void printFootnotesAtTheFoot();
    void printFootnoteCarriesOver();
    void printMovedPictureMakesRoomForNotes();
    void printFootnotesQueueInOrder();
    void printMovedPictureNoteOnceAfterCarriedNote();
    void gapsShrinkToKeepABlock();
    void gapsShrinkNoMoreThanTheirGlue();
    void gapsShrinkForMoreLines();
    void gapsStretchToTheFoot();
    void gapsStretchNoMoreThanTheirGlue();
    void gapsDoNotStretchWhereTheTextEnds();
    void gapsDoNotStretchAtAForcedBreak();
    void gapsStretchAboveFootnotes();
    void gapsDoNotStretchOntoPicturesAtTheFoot();
    void gapsFitEachColumn();
    void pageForwardKeepsLines();
    void keptLinesSetting();
    void keptLinesSkipFiguresAndTallBlocks();
    void pageForwardStopsAtEnd();
    void pageBackThroughHistory();
    void pageBackAfterLayoutChange();
    void pageBackAfterNudgeOrRevision();
    void pagesNeverSkipAnything();
    void nudgeAcrossRows();
    void nudgeStopsAtEdges();
    void positionSurvivesColumnChange();
    void positionSurvivesWidthChange();
    void lineRange();
    void startAndEnd();
    void touchesAboutAScreen();
    void cachedRowsFollowReflow();
    void shorterTextShowsItsEnd();
    void evenRowsKeepTheirListsAcrossSettling();
    void caretPastTheLastColumnMovesAsChosen();
    void caretBeforeTheFirstColumnMovesAsChosen();
    void caretFarAwayBringsItsPage();
    void newEndMovesAsChosen();
    void editedRowsFillFromThePlaceGiven();
};

void TestReadFlow::cachedRowsFollowReflow()
{
    FakeSource source;
    source.para(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 80));
    flow.nudge(3);
    source.rows[0].height = 240;
    source.rows[0].tops = topsOf(24);
    source.rows[0].cuts = paragraphCuts(source.rows[0].tops);
    const auto start = flow.reflow().start;
    ReadFlow fresh(&source);
    fresh.setGeometry(geo(1, 80));
    QCOMPARE(describe(flow.screen(), source), describe(fresh.goTo(start), source));
    QCOMPARE(describe(flow.nudge(1), source), describe(fresh.nudge(1), source));
    QCOMPARE(describe(flow.pageForward(), source), describe(fresh.pageForward(), source));
}

// The text gets shorter than the place shown (its file changed on disk): the
// last screen of what is left shows, never an empty one.
void TestReadFlow::shorterTextShowsItsEnd()
{
    FakeSource source;
    source.singles(50);
    ReadFlow flow(&source);
    Geometry geometry = geo(2, 100);
    flow.setGeometry(geometry);
    flow.goToLine(30);
    QCOMPARE(flow.screen().start.row, 30);
    const auto change = [&](int lines) {
        source.rows.clear();
        source.singles(lines);
        ++geometry.revision;
        flow.setGeometry(geometry);
    };
    // Still more than a screen: the last one (20 lines).
    change(28);
    QCOMPARE(flow.screen().start.row, 8);
    QVERIFY(flow.screen().atEnd);
    // Less than a screen: all of it, and its changes go on showing.
    for (const int lines : {3, 5, 1}) {
        change(lines);
        QCOMPARE(flow.screen().start.row, 0);
        QVERIFY(flow.screen().atStart);
        QVERIFY(flow.screen().atEnd);
    }
    // Emptied and written again (a program that saves in two steps): the
    // place is still there.
    change(50);
    flow.goToLine(30);
    change(0);
    QVERIFY(flow.screen().empty());
    flow.reflow(); // (Laid out again while empty: a change of colours.)
    change(50);
    QCOMPARE(flow.screen().start.row, 30);
    // Blank lines after the text are nothing to show either.
    source.rows.clear();
    source.singles(4);
    for (int i = 0; i < 40; ++i)
        source.gap();
    ++geometry.revision;
    flow.setGeometry(geometry);
    QCOMPARE(flow.screen().start.row, 0);
    // Asked for a place past the end.
    QCOMPARE(flow.goTo({200, 0}).start.row, 0);
    // The last row got lower than the place in it, by itself.
    source.rows.clear();
    source.singles(30);
    source.para(20);
    ++geometry.revision;
    flow.setGeometry(geometry);
    flow.goTo({30, 150});
    QVERIFY(!flow.screen().empty());
    source.rows[30].height = 40;
    source.rows[30].tops = topsOf(4);
    source.rows[30].cuts = paragraphCuts(source.rows[30].tops);
    QVERIFY(!flow.reflow().empty());
    QVERIFY(!flow.goTo({30, 80}).empty());
}

void TestReadFlow::wholeRowsFill()
{
    FakeSource source;
    for (int i = 0; i < 5; ++i)
        source.para(3);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    // 3 x 30 fit in 100; a fourth does not and has no cut, so it starts the next.
    const Screen two = flow.fill({0, 0});
    QCOMPARE(describe(two, source), QStringLiteral("0 1 2 | 3 4"));
    QCOMPARE(two.columns[0].used, 90);
    QCOMPARE(two.columns[1].used, 60);
    QVERIFY(two.atStart);
    QVERIFY(two.atEnd);
    QCOMPARE(two.end.row, 5);
}

void TestReadFlow::cutAtDeepestFit()
{
    FakeSource source;
    source.para(3);
    source.para(10); // Cuts at 20..80.
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const Screen s = flow.fill({0, 0});
    // 70 left: the deepest cut within it is 70 (3 lines remain).
    QCOMPARE(describe(s, source), QStringLiteral("0 1[0-70] | 1[70-100]"));
    QVERIFY(s.atStart);
    QVERIFY(s.atEnd);
    QCOMPARE(s.columns[0].used, 100);
}

void TestReadFlow::unbreakableTallerThanColumn()
{
    FakeSource source;
    source.figure(250, {0, 40, 80, 120, 160, 200, 240});
    ReadFlow flow(&source);
    flow.setGeometry(geo(3, 100));
    // Cut at the deepest line top within the column's height.
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0[0-80] | 0[80-160] | 0[160-250]"));

    FakeSource plain;
    plain.figure(250);
    ReadFlow flat(&plain);
    flat.setGeometry(geo(3, 100));
    // No line top inside: cut where the column ends.
    QCOMPARE(describe(flat.fill({0, 0}), plain), QStringLiteral("0[0-100] | 0[100-200] | 0[200-250]"));
}

void TestReadFlow::unbreakableMovesToNextColumn()
{
    FakeSource source;
    source.figure(50);
    source.figure(60);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 | 1"));
}

// Printing's page breaks (before top headings, at thematic breaks): the
// screen ends before the row, its other columns empty; none at the top.
void TestReadFlow::forcedPageBreaks()
{
    {
        FakeSource source;
        source.para(3);   // 0
        source.gap();     // 1
        source.heading(); // 2: a break before it
        source.para(3);   // 3
        source.breaks = {2};
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 100));
        Screen s = flow.fill({0, 0});
        // The blank before the break is dropped; the second column stays empty.
        QCOMPARE(describe(s, source), QStringLiteral("0"));
        QCOMPARE(s.columns[0].used, 30);
        QVERIFY(!s.atEnd);
        QCOMPARE(s.end, Position({2, 0}));
        s = flow.fill(s.end);
        QCOMPARE(describe(s, source), QStringLiteral("2 3"));
        QVERIFY(s.atEnd);
    }
    {
        // Nothing on the screen yet: no empty page. In a second column: the
        // screen ends there too.
        FakeSource source;
        source.heading(); // 0
        source.para(9);   // 1
        source.para(3);   // 2
        source.heading(); // 3
        source.para(2);   // 4
        source.breaks = {0, 3};
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 100));
        Screen s = flow.fill({0, 0});
        QCOMPARE(describe(s, source), QStringLiteral("0 1[0-70] | 1[70-90] 2"));
        QCOMPARE(s.end, Position({3, 0}));
        QCOMPARE(describe(flow.fill(s.end), source), QStringLiteral("3 4"));
    }
    {
        // A break at a blank row (a thematic break printed as a page break):
        // the row itself is skipped at the top of the next screen.
        FakeSource source;
        source.para(2);
        source.gap(); // 1: the rule
        source.para(2);
        source.breaks = {1};
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        Screen s = flow.fill({0, 0});
        QCOMPARE(describe(s, source), QStringLiteral("0"));
        QCOMPARE(describe(flow.fill(s.end), source), QStringLiteral("2"));
        // Read mode has no breaks: one screen.
        source.breaks.clear();
        QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 1 2"));
    }
}

void TestReadFlow::headingNotStranded()
{
    {
        FakeSource source;
        source.para(7);
        source.heading();
        source.para(5); // Cuts at 20 and 30 only: neither fits in the 10 left.
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 100));
        const Screen s = flow.fill({0, 0});
        QCOMPARE(describe(s, source), QStringLiteral("0 | 1 2"));
        QCOMPARE(s.columns[0].used, 70);
    }
    {
        // Blank space after the heading and before it goes with it.
        FakeSource source;
        source.para(7);
        source.gap();
        source.heading();
        source.para(5);
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 100));
        QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 | 2 3"));
    }
    {
        // Two headings in a row: both move.
        FakeSource source;
        source.para(7);
        source.heading();
        source.heading();
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 100));
        QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 | 1 2"));
    }
    {
        // A heading that is all a column has stays.
        FakeSource source;
        source.heading();
        source.para(9);
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 20));
        const Screen s = flow.fill({0, 0});
        QCOMPARE(describe(s, source).left(1), QStringLiteral("0"));
        QCOMPARE(s.columns[0].segments.size(), size_t(1));
    }
    {
        // The last column too: the heading starts the next page.
        FakeSource source;
        source.para(7);
        source.heading();
        source.para(5);
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        const Screen s = flow.fill({0, 0});
        QCOMPARE(describe(s, source), QStringLiteral("0"));
        QCOMPARE(s.end.row, 1);
        QVERIFY(!s.atEnd);
    }
}

void TestReadFlow::gapSkippedAtTop()
{
    FakeSource source;
    source.para(10);
    source.gap(15);
    source.para(3);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 | 2"));
    // A start on the gap is moved to what follows it.
    const Screen s = flow.fill({1, 0});
    QCOMPARE(describe(s, source), QStringLiteral("2"));
    QCOMPARE(s.start.row, 2);

    FakeSource leading;
    leading.gap();
    leading.para(2);
    ReadFlow second(&leading);
    second.setGeometry(geo(1, 100));
    QCOMPARE(second.screen().start.row, 1);
    QVERIFY(second.screen().atStart);
}

void TestReadFlow::paragraphCutRule()
{
    QCOMPARE(paragraphCuts(topsOf(0)), QList<int>());
    QCOMPARE(paragraphCuts(topsOf(3)), QList<int>());
    QCOMPARE(paragraphCuts(topsOf(4)), (QList<int>{20}));
    QCOMPARE(paragraphCuts(topsOf(6)), (QList<int>{20, 30, 40}));
    QCOMPARE(paragraphCuts(topsOf(10)), (QList<int>{20, 30, 40, 50, 60, 70, 80}));
}

void TestReadFlow::codeCutRule()
{
    QCOMPARE(codeCuts(topsOf(3)), QList<int>());
    QCOMPARE(codeCuts(topsOf(4)), (QList<int>{20}));
    QCOMPARE(codeCuts(topsOf(200)).size(), 197);
    QCOMPARE(codeCuts(topsOf(200)).first(), 20);
    QCOMPARE(codeCuts(topsOf(200)).last(), 1980);
}

// A source cut between any two lines (the source view's columns) asks for
// pieces of one line: a column is full to its last line, wherever a wrapped
// line falls; the default keeps two lines to a piece of a row cut twice.
void TestReadFlow::onePieceLinesForEveryLineCuts()
{
    class EveryLine : public FakeSource
    {
    public:
        int least = 2;
        int minPieceLines(int) override { return least; }
    };
    for (const int least : {2, 1}) {
        EveryLine source;
        source.least = least;
        source.singles(2);
        FakeRow wrapped;
        wrapped.height = 7 * lineHeight;
        wrapped.tops = topsOf(7);
        wrapped.cuts = wrapped.tops.mid(1); // After every line.
        wrapped.first = wrapped.last = source.nextLine();
        source.rows.push_back(wrapped);
        source.singles(10);
        ReadFlow flow(&source);
        flow.setGeometry(geo(3, 3 * lineHeight));
        const Screen &screen = flow.toStart();
        const Column &first = screen.columns[0];
        if (least == 2) {
            // One line of it would be alone at the bottom: it goes on in the next column.
            QCOMPARE(first.segments.size(), size_t(2));
            QCOMPARE(screen.columns[1].segments.front().yFrom, 0);
        } else {
            QCOMPARE(first.segments.size(), size_t(3));
            QCOMPARE(first.segments.back().row, 2);
            QCOMPARE(first.segments.back().yTo, lineHeight);
            QCOMPARE(first.used, 3 * lineHeight);
            QCOMPARE(screen.columns[1].segments.front().yFrom, lineHeight);
            QCOMPARE(screen.columns[1].segments.front().yTo, 4 * lineHeight);
            QCOMPARE(screen.columns[2].segments.front().yFrom, 4 * lineHeight);
        }
    }
}

void TestReadFlow::tableCutRule()
{
    // A header row of 20, then body rows of 10.
    const QList<int> five{0, 20, 30, 40, 50, 60};
    QCOMPARE(tableCuts(five, 1), (QList<int>{30, 40, 50, 60}));
    QCOMPARE(tableCuts({0, 20, 30}, 1), (QList<int>{30})); // 2 body rows: 1 + 1.
    QCOMPARE(tableCuts({0, 20}, 1), QList<int>());         // 1: no cut.
    QCOMPARE(tableCuts({0}, 1), QList<int>());
    // Two header rows.
    QCOMPARE(tableCuts({0, 10, 20, 30, 40}, 2), (QList<int>{30, 40}));
}


void TestReadFlow::tableHeaderRepeats()
{
    FakeSource source;
    source.table(12); // Header 20, body rows of 10: 140 high; cuts at 40..120.
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const Screen s = flow.fill({0, 0});
    QCOMPARE(describe(s, source), QStringLiteral("0[0-100] | h0[100-140]"));
    QVERIFY(!s.columns[0].segments[0].repeatHeader);
    QVERIFY(s.columns[1].segments[0].repeatHeader);
    // The header counts against the column.
    QCOMPARE(s.columns[1].used, 40 + 20);
    QCOMPARE(flow.drawnHeight(s.columns[1].segments[0]), 60);

    // After other rows: the part that fits goes on, the rest repeats the header.
    FakeSource after;
    after.para(3);
    after.table(12);
    ReadFlow second(&after);
    second.setGeometry(geo(2, 100));
    QCOMPARE(describe(second.fill({0, 0}), after), QStringLiteral("0 1[0-70] | h1[70-140]"));
    QCOMPARE(second.fill({0, 0}).columns[1].used, 70 + 20);

    // A page that starts inside a table has the header too.
    QCOMPARE(describe(second.fill({1, 70}), after), QStringLiteral("h1[70-140]"));
}

// A header taller than half the column is not repeated: the part under it
// had a unit of room in each column, a column per unit of the table.
void TestReadFlow::tallTableHeaderNotRepeated()
{
    FakeSource source;
    source.table(30, 120); // Header 120, body rows of 10: 420 high.
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    Position at;
    QStringList pages;
    for (int i = 0; i < 1000; ++i) {
        const Screen s = flow.fill(at);
        pages.append(describe(s, source));
        if (s.atEnd)
            break;
        at = s.end;
    }
    QCOMPARE(pages, QStringList({QStringLiteral("0[0-100]"), QStringLiteral("0[100-200]"), QStringLiteral("0[200-300]"),
                                 QStringLiteral("0[300-400]"), QStringLiteral("0[400-420]")}));
    // Half the column, or less: repeated.
    flow.setGeometry(geo(1, 240));
    QCOMPARE(describe(flow.fill({0, 230}), source), QStringLiteral("h0[230-350]"));
    flow.setGeometry(geo(1, 239));
    QCOMPARE(describe(flow.fill({0, 230}), source), QStringLiteral("0[230-420]"));
}

void TestReadFlow::tableCutsKeepOneRowEachSide()
{
    FakeSource source;
    source.table(5); // 70 high; cuts at 30 to 60.
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 65));
    // The deepest: one row goes on.
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0[0-60] | h0[60-70]"));
    flow.setGeometry(geo(2, 25));
    // Never the header alone: one body row with it, cut where the column ends.
    QVERIFY(describe(flow.fill({0, 0}), source).startsWith(QStringLiteral("0[0-25]")));

    // A table of one body row has no cut: it moves whole.
    FakeSource small;
    small.para(6);
    small.table(1);
    ReadFlow third(&small);
    third.setGeometry(geo(2, 70));
    QCOMPARE(describe(third.fill({0, 0}), small), QStringLiteral("0 | 1"));

    // A part cut again in a later column has a row at least.
    FakeSource tall;
    tall.table(12);
    ReadFlow fourth(&tall);
    fourth.setGeometry(geo(3, 45));
    const Screen s = fourth.fill({0, 0});
    for (const Column &column : s.columns) {
        for (const Segment &part : column.segments) {
            const int rows = (part.yTo - std::max(part.yFrom, 20)) / lineHeight;
            QVERIFY2(rows >= 1, qPrintable(describe(s, tall)));
        }
    }
}

// A table whose one body row is taller than a column: the header and the
// row's first lines, then the header again over the rest. Never the header
// alone in a column.
void TestReadFlow::tallTableRowBreaksBetweenItsLines()
{
    FakeSource source;
    FakeRow r;
    r.kind = RowKind::Table;
    r.header = 20;
    r.height = 20 + 15 * lineHeight; // One row of 15 lines: 170.
    r.tops = {0, 20};
    for (int i = 1; i < 15; ++i)
        r.tops.push_back(20 + i * lineHeight);
    r.cuts = r.tops.mid(3, 12); // Inside the row, 2 lines each side.
    r.first = 0;
    r.last = 2;
    source.rows.push_back(r);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0[0-100] | h0[100-170]"));

    // After a paragraph, with only the header's room left: the table starts the next column.
    FakeSource after;
    after.para(8);
    after.rows.push_back(r);
    after.rows.back().first = after.rows.back().last = after.nextLine();
    ReadFlow second(&after);
    second.setGeometry(geo(2, 100));
    const QString d = describe(second.fill({0, 0}), after);
    QVERIFY2(!d.contains(QStringLiteral("1[0-20]")), qPrintable(d));
}

void TestReadFlow::pageForwardKeepsLines()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50)); // 10 lines a screen.
    QCOMPARE(flow.screen().start.row, 0);
    QCOMPARE(flow.screen().end.row, 10);
    QVERIFY(!flow.screen().hasKept);

    const Screen &next = flow.pageForward();
    QCOMPARE(next.start.row, 8); // The last 2 lines of the page stay.
    QCOMPARE(next.end.row, 18);
    QVERIFY(next.hasKept);
    QCOMPARE(next.columns[0].segments[0].keptTo, 10);
    QCOMPARE(next.columns[0].segments[1].keptTo, 10);
    QCOMPARE(next.columns[0].segments[2].keptTo, 0);
    int kept = 0;
    for (const Column &column : next.columns) {
        for (const Segment &s : column.segments)
            kept += s.keptTo > s.yFrom ? 1 : 0;
    }
    QCOMPARE(kept, 2);
    QCOMPARE(flow.startLine(), 8);
    QCOMPARE(flow.historySize(), 1);

    // Filled again in place (a render finished, the caret moved): still the
    // screen of the page turn. Filled from another revision: not.
    QVERIFY(flow.reflow().hasKept);
    QCOMPARE(flow.screen().columns[0].segments[1].keptTo, 10);
    QCOMPARE(flow.screen().start.row, 8);
    flow.setGeometry(geo(2, 50, 100, 1));
    QCOMPARE(flow.screen().start.row, 8);
    QVERIFY(!flow.screen().hasKept);
    QVERIFY(!flow.reflow().hasKept);

    // Any other move shows them normally.
    flow.pageBack();
    QVERIFY(flow.pageForward().hasKept);
    QVERIFY(!flow.nudge(1).hasKept);
    QVERIFY(!flow.reflow().hasKept);
}

void TestReadFlow::keptLinesSetting()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.setKeptLines(0);
    const Screen &none = flow.pageForward();
    QCOMPARE(none.start.row, 10);
    QVERIFY(!none.hasKept);

    flow.setKeptLines(5);
    QCOMPARE(flow.keptLines(), 5);
    const Screen &five = flow.pageForward(); // From the page 10..19.
    QCOMPARE(five.start.row, 15);
    int kept = 0;
    for (const Segment &s : five.columns[0].segments)
        kept += s.keptTo > s.yFrom ? 1 : 0;
    QCOMPARE(kept, 5);

    flow.setKeptLines(9);
    QCOMPARE(flow.keptLines(), 5);
    flow.setKeptLines(-1);
    QCOMPARE(flow.keptLines(), 0);

    // Lines kept from inside a row: the part of the row above the boundary.
    FakeSource tall;
    tall.para(30); // 300 high.
    ReadFlow second(&tall);
    second.setKeptLines(2);
    second.setGeometry(geo(1, 100));
    const Screen &page = second.pageForward(); // Ended at the cut at 100.
    QCOMPARE(page.start.row, 0);
    QCOMPARE(page.start.y, 80);
    QCOMPARE(page.columns[0].segments[0].keptTo, 100);
    QCOMPARE(page.columns[0].segments[0].yFrom, 80);
}

// Lines of text only come back at the top of the next page: not those of a
// figure (or equation, chip, short table), nor of a block taller than a
// quarter of the column.
void TestReadFlow::keptLinesSkipFiguresAndTallBlocks()
{
    const auto keptRows = [](const Screen &screen) {
        QList<int> rows;
        for (const Column &column : screen.columns) {
            for (const Segment &s : column.segments) {
                if (s.keptTo > s.yFrom)
                    rows.push_back(s.row);
            }
        }
        return rows;
    };

    // The page ends with a figure: nothing is kept.
    {
        FakeSource source;
        source.singles(8);
        source.figure(20); // Row 8: the page ends after it.
        source.singles(12);
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        QCOMPARE(flow.screen().end.row, 9);
        const Screen &next = flow.pageForward();
        QCOMPARE(next.start.row, 9);
        QVERIFY(!next.hasKept);
        QVERIFY(keptRows(next).isEmpty());
        // ... and back where it came from.
        QCOMPARE(flow.pageBack().start.row, 0);
    }
    // Text after the figure is kept, up to the figure: one line, then two.
    for (int after = 1; after <= 3; ++after) {
        FakeSource source;
        source.singles(7 - after + 1);
        source.figure(20);
        source.singles(after);
        source.singles(12);
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        const int figureRow = 8 - after;
        QCOMPARE(flow.screen().end.row, figureRow + 1 + after);
        const Screen &next = flow.pageForward();
        const int expected = qMin(after, 2);
        QCOMPARE(next.start.row, figureRow + 1 + after - expected);
        QCOMPARE(int(keptRows(next).size()), expected);
        QVERIFY(next.start.row > figureRow);
    }
    // The same for a block that is one line and taller than a quarter of the
    // column (25 of 100), but not for one that is as high as a quarter.
    {
        FakeSource source;
        source.singles(7);
        source.block(30);
        source.singles(12);
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        QCOMPARE(flow.screen().end.row, 8);
        const Screen &next = flow.pageForward();
        QCOMPARE(next.start.row, 8);
        QVERIFY(!next.hasKept);
    }
    {
        FakeSource source;
        source.singles(7);
        source.block(25);
        source.singles(12);
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        QCOMPARE(flow.screen().end.row, 8);
        const Screen &next = flow.pageForward();
        QVERIFY(next.hasKept);
        QCOMPARE(next.start.row, 6); // The block and the line before it.
    }
    // A paragraph's lines are lines whatever the paragraph's height.
    {
        FakeSource source;
        source.para(10);
        source.singles(12);
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        const Screen &next = flow.pageForward();
        QVERIFY(next.hasKept);
        QCOMPARE(next.start.row, 0); // The paragraph's last two lines.
        QCOMPARE(next.start.y, 80);
    }
    // Several columns: the last column's end is what counts.
    {
        FakeSource source;
        source.singles(18);
        source.figure(20); // Ends the second column.
        source.singles(30);
        ReadFlow flow(&source);
        flow.setGeometry(geo(2, 100));
        QCOMPARE(flow.screen().end.row, 19);
        const Screen &next = flow.pageForward();
        QCOMPARE(next.start.row, 19);
        QVERIFY(!next.hasKept);
    }
}

void TestReadFlow::pageForwardStopsAtEnd()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.pageForward(); // 8
    flow.pageForward(); // 16
    const Screen &last = flow.pageForward(); // 24: rows 24..29.
    QCOMPARE(last.start.row, 24);
    QVERIFY(last.atEnd);
    QCOMPARE(flow.pageForward().start.row, 24);
    QCOMPARE(flow.historySize(), 3);
}

void TestReadFlow::pageBackThroughHistory()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.pageForward();
    flow.pageForward();
    QCOMPARE(flow.screen().start.row, 16);
    const int touchedBefore = source.touched.size();
    Q_UNUSED(touchedBefore);

    QCOMPARE(flow.pageBack().start.row, 8);
    QVERIFY(!flow.screen().hasKept);
    QCOMPARE(flow.historySize(), 1);
    QCOMPARE(flow.pageBack().start.row, 0);
    QVERIFY(flow.screen().atStart);
    QCOMPARE(flow.pageBack().start.row, 0);
    QCOMPARE(flow.historySize(), 0);
}

void TestReadFlow::pageBackAfterLayoutChange()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.pageForward();
    flow.pageForward();
    QCOMPARE(flow.screen().start.row, 16);

    // Three columns: the old history means nothing, the place stays.
    flow.setGeometry(geo(3, 50));
    QCOMPARE(flow.historySize(), 0);
    QCOMPARE(flow.screen().start.row, 16);
    QCOMPARE(flow.startLine(), 16);
    QVERIFY(flow.screen().atEnd);

    // The screen before ends 2 lines past 16, so a page forward from it
    // comes back to 16 and nothing is skipped.
    const Screen &before = flow.pageBack();
    QCOMPARE(before.start.row, 3);
    QCOMPARE(before.end.row, 18);
    QCOMPARE(flow.pageForward().start.row, 16);
    QCOMPARE(flow.pageBack().start.row, 3);

    // A new height does the same.
    flow.setGeometry(geo(3, 30));
    QCOMPARE(flow.screen().start.row, 3);
    const Screen &earlier = flow.pageBack();
    QVERIFY(earlier.start.row < 3);
    QVERIFY(earlier.end.row >= 3);
}

void TestReadFlow::pageBackAfterNudgeOrRevision()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.pageForward();
    flow.nudge(1); // The remembered turn no longer leads here.
    QCOMPARE(flow.screen().start.row, 9);
    QCOMPARE(flow.historySize(), 0);
    QCOMPARE(flow.pageBack().start.row, 1);
    QCOMPARE(flow.screen().end.row, 11);

    // The same layout but other rows (an edit): worked out as well.
    flow.toStart();
    flow.pageForward();
    flow.pageForward();
    QCOMPARE(flow.historySize(), 2);
    flow.setGeometry(geo(2, 50, 100, 1));
    QCOMPARE(flow.historySize(), 0);
    QCOMPARE(flow.screen().start.row, 16);
    QCOMPARE(flow.pageBack().start.row, 8);
    QCOMPARE(flow.pageForward().start.row, 16);
}

// Every kind of row, in an order made up once: pages forward touch each other
// (the next starts no later than the last ended, and later than it started)
// and so do pages back (each ends no earlier than the one it came from started).
void TestReadFlow::pagesNeverSkipAnything()
{
  for (const quint32 first : {12345u, 7u, 99991u, 31337u, 424242u}) {
    FakeSource source;
    quint32 seed = first;
    const auto next = [&seed](int n) {
        seed = seed * 1664525u + 1013904223u;
        return int((seed >> 8) % quint32(n));
    };
    for (int i = 0; i < 300; ++i) {
        switch (next(12)) {
        case 0:
            source.heading();
            break;
        case 1:
            source.gap(5 + next(20));
            break;
        case 2:
            source.table(2 + next(14));
            break;
        case 3:
            source.figure(20 + next(150));
            break;
        default:
            source.para(1 + next(14));
        }
    }
    const int geometries[][2] = {{1, 80}, {1, 200}, {2, 100}, {3, 120}, {3, 60}, {2, 45}};
    for (const auto &g : geometries) {
        for (int kept = 0; kept <= 5; kept += 2) {
            ReadFlow flow(&source);
            flow.setKeptLines(kept);
            flow.setGeometry(geo(g[0], g[1]));
            const QByteArray label = QByteArray::number(g[0]) + "x" + QByteArray::number(g[1])
                + " kept " + QByteArray::number(kept);
            QVERIFY(flow.screen().atStart);
            int pages = 1;
            std::vector<Position> starts{flow.screen().start};
            while (!flow.screen().atEnd) {
                const Position oldStart = flow.screen().start;
                const Position oldEnd = flow.screen().end;
                flow.pageForward();
                QVERIFY2(flow.screen().start > oldStart, label);
                QVERIFY2(flow.screen().start <= oldEnd, label);
                QVERIFY2(flow.screen().end > oldEnd, label);
                starts.push_back(flow.screen().start);
                QVERIFY2(++pages < 3000, label);
            }
            // Back through the history, exactly (it holds the last 256 turns).
            const size_t oldest = starts.size() > 200 ? starts.size() - 200 : 0;
            for (size_t i = starts.size() - 1; i > oldest; --i) {
                QCOMPARE(flow.screen().start, starts[i]);
                flow.pageBack();
            }
            QCOMPARE(flow.screen().start, starts[oldest]);

            // Back from the end with nothing remembered.
            flow.toEnd();
            QVERIFY2(flow.screen().atEnd, label);
            int steps = 0;
            while (!flow.screen().atStart) {
                const Position oldStart = flow.screen().start;
                flow.pageBack();
                QVERIFY2(flow.screen().start < oldStart, label);
                QVERIFY2(flow.screen().end >= oldStart, label);
                QVERIFY2(++steps < 3000, label);
            }
        }
    }
  }
}

void TestReadFlow::nudgeAcrossRows()
{
    FakeSource source;
    source.para(3);  // Row 0, lines 0..2, tops 0 10 20.
    source.gap();    // Row 1.
    source.para(2);  // Row 2.
    source.para(4);  // Row 3.
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 40)); // Never the whole document on screen.

    QCOMPARE(flow.nudge(1).start, (Position{0, 10}));
    QCOMPARE(flow.nudge(1).start, (Position{0, 20}));
    // Over the row boundary, and past the gap row, which has no lines.
    QCOMPARE(flow.nudge(1).start, (Position{2, 0}));
    QCOMPARE(flow.nudge(1).start, (Position{2, 10}));
    QCOMPARE(flow.nudge(1).start, (Position{3, 0}));
    QCOMPARE(flow.nudge(-1).start, (Position{2, 10}));
    QCOMPARE(flow.nudge(-1).start, (Position{2, 0}));
    QCOMPARE(flow.nudge(-1).start, (Position{0, 20}));
    QCOMPARE(flow.nudge(-2).start, (Position{0, 0}));
    QCOMPARE(flow.nudge(-1).start, (Position{0, 0}));
    QCOMPARE(flow.nudge(3).start, (Position{2, 0}));
    QCOMPARE(flow.startLine(), 4);
    QVERIFY(!flow.screen().hasKept);
}

void TestReadFlow::nudgeStopsAtEdges()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 50)); // 5 lines.
    QVERIFY(flow.screen().atStart);
    QCOMPARE(flow.nudge(-1).start.row, 0);
    QCOMPARE(flow.nudge(24).start.row, 24);
    QVERIFY(!flow.screen().atEnd);
    QCOMPARE(flow.nudge(1).start.row, 25); // The last line is the last on screen.
    QVERIFY(flow.screen().atEnd);
    QCOMPARE(flow.nudge(1).start.row, 25);
    QCOMPARE(flow.nudge(10).start.row, 25);
    QCOMPARE(flow.nudge(-26).start.row, 0);
    QCOMPARE(flow.nudge(100).start.row, 25); // Stops at the end.
}

void TestReadFlow::positionSurvivesColumnChange()
{
    FakeSource source;
    source.singles(100);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.goToLine(25);
    QCOMPARE(flow.screen().start.row, 25);
    flow.setGeometry(geo(3, 50));
    QCOMPARE(flow.screen().start.row, 25);
    QCOMPARE(flow.screen().columns.size(), size_t(3));
    flow.setGeometry(geo(1, 50));
    QCOMPARE(flow.screen().start.row, 25);
    QCOMPARE(flow.startLine(), 25);
    QCOMPARE(flow.positionOfLine(77), (Position{77, 0}));
    QCOMPARE(flow.lineOf({77, 0}), 77);
}

// 10 paragraphs of 8 source lines, as wide text (8 visual lines) or narrow...
// no: wider columns, fewer lines (4).
static void wrapped(FakeSource &source, int visualLines)
{
    source.rows.clear();
    for (int i = 0; i < 10; ++i)
        source.para(visualLines, 8);
}

void TestReadFlow::positionSurvivesWidthChange()
{
    FakeSource source;
    wrapped(source, 8);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100, 400));
    flow.goToLine(35); // Row 4 (lines 32..39), its 4th line.
    QCOMPARE(flow.screen().start, (Position{4, 30}));
    QCOMPARE(flow.startLine(), 35);

    // Twice as wide: half the lines. The same source line is on top (to a line).
    wrapped(source, 4);
    flow.setGeometry(geo(2, 100, 800));
    QCOMPARE(flow.screen().start.row, 4);
    QCOMPARE(flow.screen().start, (Position{4, 10}));
    QCOMPARE(flow.startLine(), 35); // Not worn down by the rounding.
    QVERIFY(qAbs(flow.lineOf(flow.screen().start) - 35) <= 1);

    // And back.
    wrapped(source, 8);
    flow.setGeometry(geo(2, 100, 400));
    QCOMPARE(flow.screen().start, (Position{4, 30}));

    // Rows rebuilt (an edit) under the same width: by source line too.
    source.rows.clear();
    source.para(4, 8);
    source.para(4, 8);
    for (int i = 0; i < 6; ++i)
        source.para(8, 8);
    flow.setGeometry(geo(2, 100, 400, 1));
    QCOMPARE(flow.screen().start.row, 4);
}

void TestReadFlow::lineRange()
{
    FakeSource source;
    source.singles(30);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    QCOMPARE(flow.lineRange().first, 0);
    QCOMPARE(flow.lineRange().last, 9);
    flow.pageForward();
    QCOMPARE(flow.lineRange().first, 8);
    QCOMPARE(flow.lineRange().last, 17);
    flow.toEnd();
    QCOMPARE(flow.lineRange().first, 20);
    QCOMPARE(flow.lineRange().last, 29);

    // A cut paragraph: only the lines above the cut count.
    FakeSource tall;
    tall.para(10);
    ReadFlow cut(&tall);
    cut.setGeometry(geo(1, 70));
    QCOMPARE(cut.lineRange().first, 0);
    QCOMPARE(cut.lineRange().last, 6);
    cut.pageForward();
    QCOMPARE(cut.lineRange().first, 5);
    QCOMPARE(cut.lineRange().last, 9);
    cut.setGeometry(geo(2, 70));
    QCOMPARE(cut.lineRange().first, 5);
    QCOMPARE(cut.lineRange().last, 9);

    // Gap rows are not lines on screen.
    FakeSource gaps;
    gaps.gap();
    gaps.para(2);
    gaps.gap();
    ReadFlow g(&gaps);
    g.setGeometry(geo(1, 100));
    QCOMPARE(g.lineRange().first, 1);
    QCOMPARE(g.lineRange().last, 2);
}

void TestReadFlow::startAndEnd()
{
    FakeSource source;
    source.singles(30);
    source.gap(); // A blank line at the end of the file.
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 50));
    flow.pageForward();
    QCOMPARE(flow.toEnd().start.row, 20);
    QVERIFY(flow.screen().atEnd);
    QVERIFY(!flow.screen().atStart);
    QCOMPARE(flow.historySize(), 0);
    QCOMPARE(flow.toStart().start.row, 0);
    QVERIFY(flow.screen().atStart);
    QVERIFY(!flow.screen().atEnd);

    // The end with a row taller than the screen.
    FakeSource tall;
    tall.para(3);
    tall.figure(250);
    ReadFlow second(&tall);
    second.setGeometry(geo(2, 100));
    const Screen &end = second.toEnd();
    QVERIFY(end.atEnd);
    QCOMPARE(end.end.row, 2);
    QCOMPARE(describe(end, tall), QStringLiteral("1[50-150] | 1[150-250]"));

    // An empty document.
    FakeSource none;
    ReadFlow empty(&none);
    empty.setGeometry(geo(2, 100));
    QVERIFY(empty.screen().empty());
    QVERIFY(empty.toEnd().atEnd);
    QVERIFY(empty.toStart().atStart);
    QVERIFY(empty.pageForward().empty());
    QVERIFY(empty.pageBack().empty());
    QVERIFY(empty.nudge(1).empty());
    QCOMPARE(empty.lineRange().first, 0);
}

// Heights are the costly part: a long document is never read through.
void TestReadFlow::touchesAboutAScreen()
{
    FakeSource source;
    source.singles(100000);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 500)); // 100 lines.
    source.touched.clear();
    flow.goToLine(50000);
    QVERIFY2(source.touched.size() < 130, qPrintable(QString::number(source.touched.size())));
    QCOMPARE(flow.screen().start.row, 50000);

    source.touched.clear();
    flow.pageForward();
    QVERIFY2(source.touched.size() < 130, qPrintable(QString::number(source.touched.size())));
    source.touched.clear();
    flow.nudge(1);
    QVERIFY2(source.touched.size() < 130, qPrintable(QString::number(source.touched.size())));
    source.touched.clear();
    flow.pageBack(); // Nothing remembered (the nudge): worked out.
    QVERIFY2(source.touched.size() < 400, qPrintable(QString::number(source.touched.size())));
    QVERIFY(flow.screen().start.row < 50000 + 100);
    source.touched.clear();
    flow.toEnd();
    QVERIFY2(source.touched.size() < 400, qPrintable(QString::number(source.touched.size())));
    QCOMPARE(flow.screen().end.row, 100000);
    source.touched.clear();
    flow.setGeometry(geo(3, 500));
    QVERIFY2(source.touched.size() < 400, qPrintable(QString::number(source.touched.size())));
    source.touched.clear();
    flow.toStart();
    QVERIFY2(source.touched.size() < 200, qPrintable(QString::number(source.touched.size())));
}


void TestReadFlow::adjustPositionsKeepsPlaces()
{
    FakeSource source; source.para(100, 1);
    ReadFlow flow(&source); flow.setGeometry(geo(2, 80));
    flow.goTo({0, 200});
    const auto original = flow.screen().start;
    flow.pageForward();
    const auto end = flow.screen().end;
    const int kept = flow.screen().columns.front().segments.front().keptTo;
    source.rows[0].height += 30;
    source.rows[0].tops = topsOf(103);
    source.rows[0].cuts = paragraphCuts(source.rows[0].tops);
    flow.adjustPositions([](Position &p) { if (p.row == 0 && p.y >= 200) p.y += 30; });
    QCOMPARE(flow.screen().end.y, end.y + 30);
    const int shifted = flow.screen().start.y;
    flow.reflow();
    QCOMPARE(flow.screen().start.y, shifted);
    QVERIFY(flow.screen().hasKept);
    QCOMPARE(flow.screen().columns.front().segments.front().keptTo, kept + 30);
    flow.pageBack();
    QCOMPARE(flow.screen().start.y, original.y + 30);
}

void TestReadFlow::adjustPositionsInvalidatesRowCache()
{
    FakeSource source; source.para(100, 1);
    ReadFlow flow(&source); flow.setGeometry(geo(2, 80));
    flow.goTo({0, 200}); // Caches the old tops.
    source.rows[0].height += 30;
    for (int &top : source.rows[0].tops) if (top >= 200) top += 30;
    source.rows[0].cuts = paragraphCuts(source.rows[0].tops);
    flow.adjustPositions([](Position &p) { if (p.row == 0 && p.y >= 200) p.y += 30; });
    // No reflow: adjustPositions itself must forget the cached tops.
    flow.nudge(-1);
    QCOMPARE(flow.screen().start.y, 190);
}

// A source that says its rows' lines are evenly spaced (a long source line).
class EvenSource : public FakeSource
{
public:
    int lineStep(int) override { return lineHeight; }
};

static std::vector<Position> pagesOf(ReadFlow &flow, int turns)
{
    std::vector<Position> out;
    flow.toStart();
    for (int i = 0; i < turns; ++i) {
        out.push_back(flow.screen().start);
        out.push_back(flow.screen().end);
        flow.pageForward();
    }
    return out;
}

void TestReadFlow::evenRowsKeepTheirListsAcrossSettling()
{
    EvenSource even;
    FakeSource plain;
    for (FakeSource *source : {static_cast<FakeSource *>(&even), &plain}) {
        source->para(3);
        source->para(2000, 1);
        source->para(4);
        FakeRow &r = source->rows[1];
        r.cuts = r.tops.mid(1); // Every line (as the source view's columns).
    }
    ReadFlow a(&even), b(&plain);
    a.setGeometry(geo(3, 400));
    b.setGeometry(geo(3, 400));
    QVERIFY(pagesOf(a, 12) == pagesOf(b, 12));
    // The long row settles: three lines more, then two fewer; no reflow in between.
    for (const int lines : {2003, 2001, 1999, 120, 2500}) {
        for (FakeSource *source : {static_cast<FakeSource *>(&even), &plain}) {
            FakeRow &r = source->rows[1];
            r.height = lines * lineHeight;
            r.tops = topsOf(lines);
            r.cuts = r.tops.mid(1);
        }
        a.goTo({1, 40 * lineHeight});
        b.goTo({1, 40 * lineHeight});
        QVERIFY(a.screen().start == b.screen().start);
        QVERIFY(a.screen().end == b.screen().end);
        a.pageForward();
        b.pageForward();
        QVERIFY(a.screen().start == b.screen().start);
        QVERIFY(a.screen().end == b.screen().end);
        a.nudge(1);
        b.nudge(1);
        QVERIFY(a.screen().start == b.screen().start);
        a.toEnd();
        b.toEnd();
        QVERIFY(a.screen().start == b.screen().start);
        QVERIFY(a.screen().end == b.screen().end);
        a.pageBack();
        b.pageBack();
        QVERIFY(a.screen().start == b.screen().start);
    }
}

void TestReadFlow::backwardScreenKeepsEndAfterAdjustment()
{
    FakeSource source; source.para(100, 1);
    ReadFlow flow(&source); flow.setGeometry(geo(2, 80));
    flow.toEnd();
    QVERIFY(flow.screen().backward);
    source.rows[0].height += 30;
    source.rows[0].tops = topsOf(103);
    source.rows[0].cuts = paragraphCuts(source.rows[0].tops);
    flow.adjustPositions([](Position &p) { if (p.row == 0) p.y += 30; });
    flow.reflow(true);
    QVERIFY(flow.screen().atEnd);
    QCOMPARE(flow.screen().end.row, 1);
    flow.pageBack();
    QVERIFY(flow.screen().backward);
    const auto end = flow.screen().end;
    flow.adjustPositions([](Position &p) { if (p.row == 0) p.y += 20; });
    flow.reflow(true);
    QCOMPARE(flow.screen().end.y, end.y + 20);
}

void TestReadFlow::reflowAfterBackwardMoveKeepsStart()
{
    // Rows that change for other reasons (an image or a sum rendered, new
    // colours) keep the screen's start after a move to the end or a page back.
    {
        FakeSource source; source.singles(60);
        ReadFlow flow(&source); flow.setGeometry(geo(2, 100));
        flow.toEnd();
        const Position start = flow.screen().start;
        QCOMPARE(start.row, 40);
        source.rows[50].height = 20; source.rows[50].tops = {0, 10};
        flow.reflow();
        QCOMPARE(flow.screen().start, start);
        QVERIFY(flow.screen().backward); // A later settlement still keeps the end.
    }
    {
        FakeSource source; source.singles(60);
        ReadFlow flow(&source); flow.setGeometry(geo(2, 100));
        flow.goTo({0, 0}); flow.goTo({30, 0}); flow.pageBack();
        const Position start = flow.screen().start;
        source.rows[15].height = 30; source.rows[15].tops = {0, 10, 20};
        flow.reflow();
        QCOMPARE(flow.screen().start, start);
    }
}

// A picture that does not fit the room left goes to the top of the next
// column, under a note; a chip stays in its place and the text after it fills
// the room.
void TestReadFlow::pictureMovesToTheNextColumn()
{
    FakeSource source;
    source.chip = 10;
    source.para(6);     // 60
    source.picture(50); // Room left: 40.
    source.para(8);     // 80
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const Screen s = flow.fill({0, 0});
    QCOMPARE(describe(s, source), QStringLiteral("0 c1 2[0-30] | f1 1 2[30-60]"));
    QCOMPARE(s.columns[0].used, 60 + 10 + 30);
    QCOMPARE(s.end.floatRow, -1);
    // The range of lines is in document order.
    QCOMPARE(flow.lineRange(s).first, 0);
    QCOMPARE(flow.lineRange(s).last, source.rows[2].first + 5);
}

// Pictures with only gaps between them move together; what does not fit goes
// on at the next page's top, before its text.
void TestReadFlow::pictureGroupMovesTogether()
{
    FakeSource source;
    source.chip = 10;
    source.para(6);     // 0
    source.picture(42); // 1
    source.gap();       // 2
    source.picture(42); // 3
    source.gap();       // 4
    source.picture(42); // 5
    source.para(10);    // 6
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    QCOMPARE(flow.pictureGroup(3), std::make_pair(1, 5));
    const Screen first = flow.goTo({0, 0});
    QCOMPARE(describe(first, source), QStringLiteral("0 c1 6[0-30] | f1 1 O3"));
    QCOMPARE(first.end.floatRow, 3);
    QVERIFY(!first.atEnd);
    const Screen &next = flow.pageForward();
    QVERIFY(!next.hasKept); // (The pictures come first: no kept lines.)
    QCOMPARE(describe(next, source), QStringLiteral("F3 3 4 5 | 6[30-100]"));
    QVERIFY(!next.atStart);
    QCOMPARE(flow.lineRange(next).first, source.rows[3].first);
    QCOMPARE(describe(flow.pageBack(), source), describe(first, source));
}

// A second picture while the first waits: the text stops there and it comes
// after the first, in its place.
void TestReadFlow::secondPictureWaitsForTheFirst()
{
    FakeSource source;
    source.chip = 10;
    source.para(5);     // 0: 50
    source.picture(85); // 1: room 80
    source.para(2);     // 2
    source.picture(30); // 3
    source.para(6);     // 4
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 130));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 c1 2 | f1 1 3"));
}

// A source with no chip (the source view): pictures move whole, as figures.
void TestReadFlow::picturesStayWithoutChips()
{
    FakeSource source;
    source.para(6);
    source.picture(50);
    source.para(8);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 | 1 2[0-50]"));
}

// Printing: a picture that does not fit moves on with no chip and no notes,
// and the text after it fills the room; pictures move one by one.
void TestReadFlow::printPicturesMoveAlone()
{
    PrintSource source;
    source.para(6);     // 0: 60
    source.picture(50); // 1: room 40
    source.gap();       // 2
    source.picture(20); // 3
    source.para(8);     // 4
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    QCOMPARE(flow.pictureGroup(1), std::make_pair(1, 1));
    const Screen first = flow.fill({0, 0});
    // The second picture waits for the first: the text stops there (and
    // the blank before it goes).
    QCOMPARE(describe(first, source), QStringLiteral("0 c1"));
    QCOMPARE(first.columns[0].used, 60);
    QCOMPARE(describe(flow.fill(first.end), source), QStringLiteral("F1 1 2 3 4[0-20]"));
}

// A picture that would fit if it were up to 15% smaller is drawn so, in its
// place; one that needs more moves on.
void TestReadFlow::printPictureShrinksToStay()
{
    PrintSource source;
    source.shrinks = true;
    source.para(6);     // 0: room 40
    source.picture(45); // 1: 40 is 89%
    source.para(4);     // 2
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 1~40"));
    source.rows[1].height = 60; // 40 is 67%
    ReadFlow again(&source);
    again.setGeometry(geo(1, 100));
    QCOMPARE(describe(again.fill({0, 0}), source), QStringLiteral("0 c1 2"));
}

// Place::Top: at the top of the next column, unless it is at the top of this one.
void TestReadFlow::printPictureAtTheTop()
{
    PrintSource source;
    source.para(3);     // 0
    source.picture(20); // 1
    source.para(10);    // 2
    source.places[1] = Place::Top;
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen first = flow.fill({0, 0});
    QCOMPARE(describe(first, source), QStringLiteral("0 c1 2[0-70]"));
    QCOMPARE(describe(flow.fill(first.end), source), QStringLiteral("F1 1 2[70-100]"));
    // At the top already: it stays.
    QCOMPARE(describe(flow.fill({1, 0}), source), QStringLiteral("1 2[0-80]"));
}

// Place::Bottom: at the foot of the column where it fits, the text after it
// above it; else at the foot of the next column.
void TestReadFlow::printPictureAtTheBottom()
{
    PrintSource source;
    source.para(3);     // 0: 30
    source.picture(20); // 1
    source.para(4);     // 2: 40
    source.para(4);     // 3: room 10
    source.places[1] = Place::Bottom;
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen first = flow.fill({0, 0});
    QCOMPARE(describe(first, source), QStringLiteral("0 2 b1"));
    QCOMPARE(first.columns[0].bottomUsed, 20);
    QCOMPARE(first.end.row, 3);

    PrintSource later;
    later.para(9);     // 0: room 10
    later.picture(20); // 1
    later.para(4);     // 2
    later.places[1] = Place::Bottom;
    ReadFlow next(&later);
    next.setGeometry(geo(1, 100));
    const Screen a = next.fill({0, 0});
    QCOMPARE(describe(a, later), QStringLiteral("0 c1"));
    QCOMPARE(describe(next.fill(a.end), later), QStringLiteral("2 b1"));
}

// Footnotes at the foot of the column of their first reference, under a
// rule: a line that refers to one fits only with it.
void TestReadFlow::printFootnotesAtTheFoot()
{
    PrintSource source;
    source.para(5); // 0: refers to note 0 at 10
    source.para(5); // 1: refers to note 1 at 30
    source.para(3); // 2: refers to note 0 again
    source.refs = {{0, 10, 0}, {1, 30, 1}, {2, 0, 0}};
    source.notes = {20, 30};
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen first = flow.fill({0, 0});
    // 50 + rule 5 + note 20: 25 left, the first 2 lines of row 1 (its
    // reference is in its fourth).
    QCOMPARE(describe(first, source), QStringLiteral("0 1[0-20] n0[0-20]"));
    QCOMPARE(first.columns[0].footnotesUsed, 25);
    QCOMPARE(first.end.note, 1);
    // Note 0 is placed: the second reference to it adds nothing.
    QCOMPARE(describe(flow.fill(first.end), source), QStringLiteral("1[20-50] 2 n1[0-30]"));
}

// A line that first refers to two notes, the first too long for the
// column: both wait for the next columns' feet and are placed there in
// order, the second after all of the first (none is left out).
void TestReadFlow::printFootnotesQueueInOrder()
{
    PrintSource source;
    source.para(1);  // 0: refers to notes 0 and 1
    source.para(20); // 1
    source.refs = {{0, 0, 0}, {0, 0, 1}};
    source.notes = {120, 20};
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    QList<int> heights = {0, 0};
    QList<int> order;
    Position at{0, 0};
    for (int screens = 0; screens < 20; ++screens) {
        const Screen screen = flow.fill(at);
        for (const Segment &s : screen.columns[0].footnotes) {
            heights[s.row] += s.yTo - s.yFrom;
            if (order.isEmpty() || order.constLast() != s.row)
                order.append(s.row);
        }
        if (screen.atEnd)
            break;
        at = screen.end;
    }
    QCOMPARE(heights, QList<int>({120, 20}));
    QCOMPARE(order, QList<int>({0, 1}));
}

// A picture at the bottom referring to a note while a long note goes on
// over the next columns, and text after it referring to another: each note
// is placed once, in full (the picture's was placed with it, and again
// among the notes waiting after the long one).
void TestReadFlow::printMovedPictureNoteOnceAfterCarriedNote()
{
    PrintSource source;
    source.para(1);     // 0: refers to note 0 (long)
    source.picture(20); // 1: at the bottom, refers to note 1
    source.para(20);    // 2: refers to note 2
    source.refs = {{0, 0, 0}, {1, 0, 1}, {2, 0, 2}};
    source.notes = {300, 10, 10};
    source.places[1] = Place::Bottom;
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    QList<int> heights = {0, 0, 0};
    QList<int> order;
    bool picture = false;
    Position at{0, 0};
    for (int screens = 0; screens < 40; ++screens) {
        const Screen screen = flow.fill(at);
        for (const Segment &s : screen.columns[0].footnotes) {
            heights[s.row] += s.yTo - s.yFrom;
            if (order.isEmpty() || order.constLast() != s.row)
                order.append(s.row);
            source.placedNotes.insert(s.row);
        }
        for (const Segment &s : screen.columns[0].bottom)
            picture = picture || s.row == 1;
        if (screen.atEnd)
            break;
        at = screen.end;
    }
    QVERIFY(picture);
    QCOMPARE(heights, QList<int>({300, 10, 10}));
    QCOMPARE(order.count(1), 1);
    QCOMPARE(order.count(2), 1);
}

// A picture moved on to a column whose foot holds the rest of a footnote:
// placed there only if it fits above it (at the foot, or at the top), else
// the text fills the column and the picture waits for the next (it ran off
// the column).
void TestReadFlow::printMovedPictureMakesRoomForNotes()
{
    for (const Place place : {Place::Bottom, Place::InText}) {
        PrintSource source;
        source.para(2);     // 0: refers to note 0
        source.picture(80); // 1: no room after the note
        source.para(20);    // 2
        source.refs = {{0, 0, 0}};
        source.notes = {120};
        source.places[1] = place;
        ReadFlow flow(&source);
        flow.setGeometry(geo(1, 100));
        Position at{0, 0};
        bool placed = false;
        for (int screens = 0; screens < 10; ++screens) {
            const Screen screen = flow.fill(at);
            const Column &column = screen.columns[0];
            int used = column.reserved();
            for (const Segment &s : column.segments)
                used += flow.drawnHeight(s);
            QVERIFY2(used <= 100, qPrintable(QStringLiteral("%1: %2").arg(screens).arg(describe(screen, source))));
            const auto hasPicture = [](const std::vector<Segment> &segments) {
                return std::any_of(segments.begin(), segments.end(),
                                   [](const Segment &s) { return s.row == 1 && s.part == Segment::Part::Row; });
            };
            placed = placed || hasPicture(column.segments) || hasPicture(column.bottom);
            if (screen.atEnd)
                break;
            at = screen.end;
        }
        QVERIFY(placed);
    }
}

// A footnote too long for the room left: cut after a line, the rest at the
// foot of the next column, first.
void TestReadFlow::printFootnoteCarriesOver()
{
    PrintSource source;
    source.para(2);  // 0: refers to note 0
    source.para(20); // 1
    source.refs = {{0, 0, 0}};
    source.notes = {120};
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen first = flow.fill({0, 0});
    // 20 + rule 5: 75 left, 7 lines of the note.
    QCOMPARE(describe(first, source), QStringLiteral("0 n0[0-70]"));
    QCOMPARE(first.end.note, 0);
    QCOMPARE(first.end.noteY, 70);
    QVERIFY(!first.atEnd);
    // The rest, as much as half the column holds.
    const Screen second = flow.fill(first.end);
    QCOMPARE(describe(second, source), QStringLiteral("1[0-50] n0[70-110]"));
    const Screen third = flow.fill(second.end);
    QCOMPARE(describe(third, source), QStringLiteral("1[50-130] n0[110-120]"));
    QCOMPARE(third.end.noteY, -1);
}

// Three paragraphs of 3 lines (which cannot be cut) and gaps of 10: 110 in
// a column of 100. The gaps giving up 5 each, the last stays.
void TestReadFlow::gapsShrinkToKeepABlock()
{
    GlueSource source;
    source.para(3);
    source.gap(10);
    source.para(3);
    source.gap(10);
    source.para(3);
    source.para(3); // (So that the column does not end with the text.)
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    // Without glue it moves on.
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 1 2"));
    source.glue = {0, 5};
    flow.forgetRows();
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 3 4"));
    const Column &column = screen.columns.front();
    QCOMPARE(glueOf(column), QList<int>({0, -5, 0, -5, 0}));
    QCOMPARE(drawnTops(flow, column), QList<int>({0, 30, 35, 65, 70, 100}));
    QCOMPARE(column.used, 100);
}

void TestReadFlow::gapsShrinkNoMoreThanTheirGlue()
{
    GlueSource source;
    source.glue = {0, 4}; // 8 in all: 2 short.
    source.para(3);
    source.gap(10);
    source.para(3);
    source.gap(10);
    source.para(3);
    source.para(3);
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    // As without glue, and nothing tightened: there is room left, but the
    // next does not fit, and stretching is not asked.
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2"));
    QCOMPARE(glueOf(screen.columns.front()), QList<int>({0, 0, 0}));
    // A gap never gives up more than it has.
    source.glue = {0, 50};
    flow.forgetRows();
    const Screen whole = flow.fill({0, 0});
    for (const Segment &s : whole.columns.front().segments)
        QVERIFY(s.glue >= -(s.yTo - s.yFrom));
}

// A paragraph cut where the column ends takes more of its lines (the cut
// rules kept: two lines each side) when the gaps above give up room.
void TestReadFlow::gapsShrinkForMoreLines()
{
    GlueSource source;
    source.para(3);
    source.gap(10);
    source.para(3);
    source.gap(10);
    source.para(8); // 80: 20 fits, cut after 2 lines; with 10 more, 3.
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    QCOMPARE(describe(flow.fill({0, 0}), source), QStringLiteral("0 1 2 3 4[0-20]"));
    source.glue = {0, 5};
    flow.forgetRows();
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 3 4[0-30]"));
    QCOMPARE(drawnTops(flow, screen.columns.front()).constLast(), 100);
}

// A column that ends because what follows cannot be cut ends at its foot:
// the leftover room is spread over its gaps, in proportion to their glue.
void TestReadFlow::gapsStretchToTheFoot()
{
    GlueSource source;
    source.glue = {15, 0};
    source.para(2);
    source.gap(10);
    source.para(2);
    source.gap(10);
    source.para(2);
    source.gap(10);
    source.para(3); // 30 more: 120 in all.
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 3 4"));
    const Column &column = screen.columns.front();
    // 80 used, 20 left: 10 a gap.
    QCOMPARE(glueOf(column), QList<int>({0, 10, 0, 10, 0}));
    QCOMPARE(drawnTops(flow, column), QList<int>({0, 20, 40, 60, 80, 100}));
    QCOMPARE(column.used, 100);
}

void TestReadFlow::gapsStretchNoMoreThanTheirGlue()
{
    GlueSource source;
    source.glue = {9, 0}; // 18 in all, 20 needed: short, as it is.
    source.para(2);
    source.gap(10);
    source.para(2);
    source.gap(10);
    source.para(2);
    source.gap(10);
    source.para(3);
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 3 4"));
    QCOMPARE(glueOf(screen.columns.front()), QList<int>({0, 0, 0, 0, 0}));
    QCOMPARE(screen.columns.front().used, 80);
}

// Where the text ends, the column stays as it is (and the blank lines at
// the end are no gap between two things).
void TestReadFlow::gapsDoNotStretchWhereTheTextEnds()
{
    GlueSource source;
    source.glue = {50, 0};
    source.para(3);
    source.gap(10);
    source.para(3);
    source.gap(10);
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    QVERIFY(screen.atEnd);
    for (const Segment &s : screen.columns.front().segments)
        QCOMPARE(s.glue, 0);
}

void TestReadFlow::gapsDoNotStretchAtAForcedBreak()
{
    GlueSource source;
    source.glue = {50, 0};
    source.para(3);
    source.gap(10);
    source.para(3);
    source.gap(10);
    const int broken = source.para(3);
    source.breaks.insert(broken);
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2"));
    QCOMPARE(glueOf(screen.columns.front()), QList<int>({0, 0, 0}));
}

// Footnotes stay at the foot: the text stretches down to them.
void TestReadFlow::gapsStretchAboveFootnotes()
{
    GlueSource source;
    source.glue = {20, 0};
    source.para(3); // 0: refers to note 0
    source.gap(10);
    source.para(3);
    source.gap(10);
    source.para(3); // 4: does not fit
    source.refs = {{0, 0, 0}};
    source.notes = {10}; // With the rule: 15.
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 n0[0-10]"));
    const Column &column = screen.columns.front();
    // 70 used and 15 of notes: 15 spread.
    QCOMPARE(glueOf(column), QList<int>({0, 15, 0}));
    QCOMPARE(column.used + column.reserved(), 100);
}

// A picture at the foot has no space over it: the text is not brought down
// onto it.
void TestReadFlow::gapsDoNotStretchOntoPicturesAtTheFoot()
{
    GlueSource source;
    source.glue = {20, 0};
    source.para(2);
    source.gap(10);
    source.para(2);
    const int picture = source.picture(30);
    source.places.insert(picture, Place::Bottom);
    source.gap(10);
    source.para(2);
    source.gap(10);
    source.para(3); // Does not fit.
    ReadFlow flow(&source);
    flow.setGeometry(geo(1, 100));
    const Screen screen = flow.fill({0, 0});
    // 50 of text and 30 of picture: 20 left, which the gap could take.
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 b3"));
    QCOMPARE(glueOf(screen.columns.front()), QList<int>({0, 0, 0}));
}

// In two columns, each is fitted on its own: the first tightened to keep
// a paragraph, the second (where the text ends) left as it is.
void TestReadFlow::gapsFitEachColumn()
{
    GlueSource source;
    source.glue = {0, 5};
    source.para(3);
    source.gap(10);
    source.para(3);
    source.gap(10);
    source.para(3); // 110: fits the first with the gaps tightened
    source.gap(10);
    source.para(3);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const Screen screen = flow.fill({0, 0});
    QCOMPARE(describe(screen, source), QStringLiteral("0 1 2 3 4 | 6"));
    QCOMPARE(glueOf(screen.columns[0]), QList<int>({0, -5, 0, -5, 0}));
    QCOMPARE(glueOf(screen.columns[1]), QList<int>({0}));
}

// Rows of a line each, two columns of ten: the caret on the line after the
// screen moves it on by a column, by a line or by a page, and so does one a
// few lines after.
void TestReadFlow::caretPastTheLastColumnMovesAsChosen()
{
    FakeSource source;
    source.singles(200);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const auto after = [&](int row, CaretMove how) {
        flow.goTo({0, 0});
        flow.showCaret({row, 0}, how);
        return flow.screen().start.row;
    };
    for (const CaretMove how : {CaretMove::Column, CaretMove::Lines, CaretMove::Page}) {
        QCOMPARE(after(0, how), 0); // On the screen: nothing moves.
        QCOMPARE(after(19, how), 0);
    }
    QCOMPARE(after(20, CaretMove::Column), 10);
    QCOMPARE(after(25, CaretMove::Column), 10);
    QCOMPARE(after(20, CaretMove::Lines), 1);
    QCOMPARE(after(25, CaretMove::Lines), 6);
    QCOMPARE(after(20, CaretMove::Page), 20);
    QCOMPARE(after(25, CaretMove::Page), 25);
    // One column: a column on would leave nothing of the text before, so it
    // flows.
    flow.setGeometry(geo(1, 100));
    QCOMPARE(after(10, CaretMove::Column), 1);
    QCOMPARE(after(10, CaretMove::Page), 10);
}

void TestReadFlow::caretBeforeTheFirstColumnMovesAsChosen()
{
    FakeSource source;
    source.singles(200);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const auto after = [&](int row, CaretMove how) {
        flow.goTo({50, 0});
        flow.showCaret({row, 0}, how);
        return flow.screen().start.row;
    };
    QCOMPARE(after(49, CaretMove::Column), 40);
    QCOMPARE(after(45, CaretMove::Column), 40);
    QCOMPARE(after(49, CaretMove::Lines), 49);
    QCOMPARE(after(45, CaretMove::Lines), 45);
    QCOMPARE(after(49, CaretMove::Page), 30); // The page that ends with it.
    QCOMPARE(flow.lineRange().last, 49);
    QCOMPARE(after(45, CaretMove::Page), 26);
    // Near the start there is no whole page before: the first.
    flow.goTo({5, 0});
    flow.showCaret({4, 0}, CaretMove::Page);
    QCOMPARE(flow.screen().start.row, 0);
}

// Find, Go to Line: the page that starts with it, whatever the choice; at
// the end of the text the last full page.
void TestReadFlow::caretFarAwayBringsItsPage()
{
    FakeSource source;
    source.singles(200);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    for (const CaretMove how : {CaretMove::Column, CaretMove::Lines, CaretMove::Page}) {
        flow.goTo({0, 0});
        flow.showCaret({100, 0}, how);
        QCOMPARE(flow.screen().start.row, 100);
        flow.showCaret({20, 0}, how);
        QCOMPARE(flow.screen().start.row, 20);
        flow.showCaret({195, 0}, how);
        QCOMPARE(flow.screen().start.row, 180);
        source.touched.clear();
        flow.showCaret({60, 0}, how);
        QVERIFY2(source.touched.size() < 100, qPrintable(QString::number(source.touched.size())));
    }
}

// Lines came in after the end (a file another program writes): the last one
// shows, the screen moved on as typing them would have moved it.
void TestReadFlow::newEndMovesAsChosen()
{
    FakeSource source;
    source.singles(120);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    const auto after = [&](int last, CaretMove how) {
        flow.goTo({0, 0});
        flow.showEnd({last, 0}, how);
        return flow.screen().start.row;
    };
    for (const CaretMove how : {CaretMove::Column, CaretMove::Lines, CaretMove::Page})
        QCOMPARE(after(19, how), 0); // On the screen: nothing moves.
    QCOMPARE(after(20, CaretMove::Column), 10);
    QCOMPARE(after(35, CaretMove::Column), 20); // A column, and another.
    QCOMPARE(after(20, CaretMove::Lines), 1);
    // By a page: from the first line that did not show, not from the last.
    QCOMPARE(after(25, CaretMove::Page), 20);
    QCOMPARE(after(45, CaretMove::Page), 40);
    // Very many: the last screen.
    for (const CaretMove how : {CaretMove::Column, CaretMove::Lines, CaretMove::Page})
        QCOMPARE(after(119, how), 100);
}

// An edit made other rows: the screen fills from where its text went, also
// from inside a row, and the page history is forgotten.
void TestReadFlow::editedRowsFillFromThePlaceGiven()
{
    FakeSource source;
    for (int i = 0; i < 20; ++i)
        source.para(8, 1);
    ReadFlow flow(&source);
    flow.setGeometry(geo(2, 100));
    flow.goTo({3, 30});
    QCOMPARE(flow.screen().start, (Position{3, 30}));
    // A row more, before it.
    source.rows.insert(source.rows.begin(), source.rows.front());
    flow.setGeometry(geo(2, 100, 100, 1), Position{4, 30});
    QCOMPARE(flow.screen().start, (Position{4, 30}));
    // Without a place: the row with the first source line.
    flow.setGeometry(geo(2, 100, 100, 2));
    QCOMPARE(flow.screen().start.y, 0);
}

QTEST_APPLESS_MAIN(TestReadFlow)
#include "test_readflow.moc"
