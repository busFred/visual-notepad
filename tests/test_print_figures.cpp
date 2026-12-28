// Printing a Markdown file: figures and tables as items (ids, names,
// numbers, captions, their own choices), where figures go (their width,
// place, the text beside a narrow one, a little smaller to stay), how wide
// tables fit (the margins, smaller text, sideways pages, columns split over
// pages), the paragraph that says where an item went, footnotes at the foot
// of the page, and single lines at a page's edge. Set VN_SCREENSHOT_DIR to
// also save pages showing each.
#include "Settings.h"
#include "Theme.h"
#include "markdown/BlockRenderer.h"
#include "markdown/DiagramDrawing.h"
#include "markdown/MathRenderer.h"
#include "markdown/RemoteImages.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"
#include "HeldPool.h"
#include "ThreadCpuTime.h"

#include <QBuffer>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

using namespace vn;
using namespace vn::print;

namespace {

PageSetup letter()
{
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::Letter);
    return setup;
}

const QSizeF content = letter().contentRect().size(); // 468 x 648

// As the Print window lays a Letter page out: its paper and margins known.
MarkdownSource::Options options(int columns = 1)
{
    MarkdownSource::Options o;
    o.columns = columns;
    o.paper = letter().paperSize();
    o.margins = letter().margin();
    return o;
}

QString paragraph(int n, int words = 60)
{
    QStringList list;
    for (int i = 0; i < words; ++i)
        list.append(i % 9 == 0 ? QStringLiteral("p%1w%2").arg(n).arg(i) : QStringLiteral("lorem"));
    return list.join(u' ');
}

QString paragraphs(int count, int words = 60, int from = 0)
{
    QString text;
    for (int i = 0; i < count; ++i)
        text += paragraph(from + i, words) + QStringLiteral("\n\n");
    return text;
}

// A picture file, `width` x `height` pixels, a gradient with a frame.
void makePicture(const QString &dir, const QString &name, int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    QPainter painter(&image);
    QLinearGradient gradient(0, 0, width, height);
    gradient.setColorAt(0, QColor(0x2f, 0x6f, 0xb8));
    gradient.setColorAt(1, QColor(0xe8, 0xa0, 0x3c));
    painter.fillRect(image.rect(), gradient);
    painter.setPen(QPen(Qt::black, 4));
    painter.drawRect(image.rect().adjusted(2, 2, -3, -3));
    painter.end();
    QVERIFY(image.save(QDir(dir).filePath(name)));
}

// A pipe table: `columns` columns of `cell` text, `rows` body rows.
QString table(int columns, int rows, const QString &cell = QStringLiteral("value"), const QString &first = QStringLiteral("Run"))
{
    QString text = QStringLiteral("| ") + first + QStringLiteral(" |");
    for (int c = 1; c < columns; ++c)
        text += QStringLiteral(" Metric %1 |").arg(c);
    text += QStringLiteral("\n|") + QStringLiteral("---|").repeated(columns) + u'\n';
    for (int r = 0; r < rows; ++r) {
        text += QStringLiteral("| Run %1 |").arg(r + 1);
        for (int c = 1; c < columns; ++c)
            text += QStringLiteral(" %1%2 |").arg(cell).arg(r * columns + c);
        text += u'\n';
    }
    return text;
}

// Every footnote is on the pages (each a pageContents listing) once: notes
// 0 to count - 1, the parts of each page after page (and column after
// column), each going on where the one before ended, the last ending it;
// with inOrder, each first printed after the one before it. Empty, or what
// is wrong.
QString notesOnceIn(const QList<QList<MarkdownSource::Placed>> &pages, int count, bool inOrder = true)
{
    struct State
    {
        qreal end = 0;
        bool started = false, ended = false;
    };
    std::vector<State> notes(size_t(qMax(0, count)));
    int started = 0; // (Notes first printed so far.)
    for (int page = 0; page < pages.size(); ++page) {
        for (const MarkdownSource::Placed &p : pages[page]) {
            if (!p.footnote)
                continue;
            if (p.note < 0 || p.note >= count)
                return QStringLiteral("page %1: note %2 of %3").arg(page).arg(p.note).arg(count);
            State &n = notes[size_t(p.note)];
            if (!n.started) {
                if (inOrder && p.note != started)
                    return QStringLiteral("page %1: note %2 first printed before note %3").arg(page).arg(p.note).arg(started);
                ++started;
            }
            if (n.ended)
                return QStringLiteral("page %1: note %2 again, after its end").arg(page).arg(p.note);
            if (qAbs(p.noteFrom - n.end) > 1e-6)
                return QStringLiteral("page %1: note %2 from %3, not %4").arg(page).arg(p.note).arg(p.noteFrom).arg(n.end);
            if (p.height <= 0)
                return QStringLiteral("page %1: an empty part of note %2").arg(page).arg(p.note);
            n.end = p.noteFrom + p.height;
            n.started = true;
            n.ended = p.noteEnds;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (!notes[size_t(i)].ended)
            return QStringLiteral("note %1 %2").arg(i).arg(notes[size_t(i)].started ? QStringLiteral("cut short at %1").arg(notes[size_t(i)].end)
                                                                                     : QStringLiteral("missing"));
    }
    return {};
}

QString notesOnce(const MarkdownSource &source, int count, bool inOrder = true)
{
    QList<QList<MarkdownSource::Placed>> pages;
    for (int page = 0; page < source.pageCount(); ++page)
        pages.append(source.pageContents(page));
    return notesOnceIn(pages, count, inOrder);
}

QList<MarkdownSource::Placed> placedOf(const MarkdownSource &source, int page, md::RowKind kind)
{
    QList<MarkdownSource::Placed> result;
    for (const MarkdownSource::Placed &p : source.pageContents(page)) {
        if (p.kind == kind && !p.beside && !p.footnote)
            result.append(p);
    }
    return result;
}

// The page of the first placed part showing source line `line`.
int pageOfLine(const MarkdownSource &source, int line)
{
    for (int page = 0; page < source.pageCount(); ++page) {
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (!p.footnote && p.firstLine <= line && line <= p.lastLine)
                return page;
        }
    }
    return -1;
}

int lineOf(const QString &text, const QString &needle)
{
    const qsizetype at = text.indexOf(needle);
    return at < 0 ? -1 : int(QStringView(text).left(at).count(u'\n'));
}

// Whether any pixel in `rect` of `image` is darker than light grey.
bool hasInk(const QImage &image, const QRect &rect)
{
    const QRect r = rect.intersected(image.rect());
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) {
            if (qGray(image.pixel(x, y)) < 200)
                return true;
        }
    }
    return false;
}

// The longest run of pixels on a line of `image` all of one light grey, as
// the footnote rule is (lighter where it is smoothed over two lines of
// pixels); glyphs' edges and table lines make short ones only.
int longestRuleRun(const QImage &image)
{
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    const auto ruleGrey = [](QRgb c) {
        return qRed(c) == qGreen(c) && qGreen(c) == qBlue(c) && qRed(c) >= 0xa0 && qRed(c) < 0xf0;
    };
    int longest = 0;
    for (int y = 0; y < rgb.height(); ++y) {
        int run = 0;
        for (int x = 0; x < rgb.width(); ++x) {
            const QRgb c = rgb.pixel(x, y);
            run = !ruleGrey(c) ? 0 : run > 0 && c == rgb.pixel(x - 1, y) ? run + 1 : 1;
            longest = qMax(longest, run);
        }
    }
    return longest;
}

QString shaStart(const QString &source)
{
    return QString::fromLatin1(QCryptographicHash::hash(source.toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
}

bool hasBeside(const MarkdownSource &source)
{
    const QList<MarkdownSource::Placed> placed = source.pageContents(0);
    return std::any_of(placed.begin(), placed.end(), [](const MarkdownSource::Placed &p) { return p.beside; });
}

ItemChoices choice(const MarkdownSource &source, int item)
{
    ItemChoices c;
    c.id = source.items().at(item).id;
    return c;
}

// Lays out again with these choices for its items.
void relayout(MarkdownSource &source, MarkdownSource::Options o, const QList<ItemChoices> &items)
{
    o.items = items;
    source.setOptions(o);
    source.paginate(content);
}

void saveScreenshot(const MarkdownSource &source, int page, const QString &name)
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        return;
    QDir().mkpath(dir);
    DocumentInfo info;
    info.name = name + QStringLiteral(".md");
    renderPage(letter(), info, source, page, 850).save(QDir(dir).filePath(QStringLiteral("%1-p%2.png").arg(name).arg(page + 1)));
}

// A table whose header row is `headerLines` lines high (line breaks in its
// first cell), `rows` body rows, the body row `noteRow` referring to
// footnote [^a] (-1: none).
QString tallHeaderTable(int headerLines, int rows, int noteRow = -1)
{
    QString text = QStringLiteral("| ");
    for (int i = 0; i < headerLines; ++i)
        text += QStringLiteral("h%1<br>").arg(i);
    text += QStringLiteral(" | Value |\n|---|---|\n");
    for (int r = 0; r < rows; ++r)
        text += QStringLiteral("| Row %1%2 | cell |\n").arg(r).arg(r == noteRow ? QStringLiteral("[^a]") : QString());
    return text;
}

// Ends the test program, failing, if the scope is not left within `seconds`:
// a layout that never ends fails the run instead of hanging it (and growing
// without bound).
class Watchdog
{
public:
    Watchdog(int seconds, const char *what)
        : m_thread([this, seconds, what] {
            std::unique_lock lock(m_mutex);
            if (!m_left.wait_for(lock, std::chrono::seconds(seconds), [this] { return m_finished; })) {
                std::fprintf(stderr, "FAIL!  : %s did not finish within %d s\n", what, seconds);
                std::fflush(stderr);
                std::_Exit(1);
            }
        })
    {
    }
    ~Watchdog()
    {
        {
            std::lock_guard lock(m_mutex);
            m_finished = true;
        }
        m_left.notify_all();
        m_thread.join();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_left;
    bool m_finished = false;
    std::thread m_thread; // (Last: it starts once the others are made.)
};

} // namespace

class TestPrintFigures : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();

    void itemsAndIds();
    void htmlPictureIds();
    void itemsKeepTheirChoices();
    void numbersAndCaptions();
    void figureWidths();
    void figureSizedInVisual();
    void wideDiagramFitsThePage();
    void figureAtTopOrBottom();
    void figureOnItsOwnPage();
    void textBesideNarrowPicture();
    void justifiedText();
    void noWrapInTwoColumns();
    void pictureShrinksToStay();
    void unnumberedPictureKeepsItsPlace();
    void movedFigureKeepsTheRest();
    void mentionsOnlyMovedItems();
    void tableFits();
    void tableIntoMargins();
    void tableSmallerNotWrapped();
    void tableSideways();
    void tableSplitByColumns();
    void tableSplitWrapsLongCells();
    void tableChoices();
    void sidewaysPdf();
    void sidewaysEquation();
    void footnotesAtPageFoot();
    void footnoteCarriesOver();
    void footnotesOfTablesOnOwnPages();
    void tallHeaderTableWithNoteOnOwnPagesEnds();
    void tallTableHeaderPrintedOnce();
    void linkAddressesAsFootnotes();
    void singleLinesAtPageEdges();
    void itemChoicesRoundTrip();
    void windowPassesChoices();
    void largeDocumentStaysFast();
    void picturesHeldAreBounded();
    void blocksKeptAreBounded();
    void figureKeepsLinkNotesWherePlaced();
    void longNoteOnSidewaysTableCarriesOver();
    void noteOnTinySidewaysPageEnds();
    void noRuleWhereNoRoomForIt();
    void layoutHasPageBudget();
    void longNoteOnShortPagesEnds();
    void movedFigureNoteAfterCarriedNoteOnce();
    void movedFigureNoteOnItsPage();
    void notesOnceChecksOrder();
    void notePicturesHeldAreBounded();
    void figureBlocksKeptAreBounded();
    void diagramDrawingsHeldAreBounded();
    void pageReadyStaysReady();
    void bottomAndFootnoteDiagramsAreWaitedFor();
    void pagePastTheLimitsIsStillReady();
    void downloadedPicturesHeldAreBounded();

private:
    QTemporaryDir m_dir;
};

void TestPrintFigures::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
    makePicture(m_dir.path(), QStringLiteral("wide.png"), 1600, 800);
    makePicture(m_dir.path(), QStringLiteral("profile.png"), 240, 600);
    makePicture(m_dir.path(), QStringLiteral("tall.png"), 800, 1000);
    makePicture(m_dir.path(), QStringLiteral("small.png"), 200, 150);
}

// Figures (pictures on their own, diagrams) and tables in the document's
// order: ids from their kind, place and source; names; pages; summaries.
// HTML pictures, their attributes quoted any way: named by their address
// (so that their ids follow them when they change places) and described by
// their alt text.
void TestPrintFigures::htmlPictureIds()
{
    const QString wide = QStringLiteral("<img src='wide.png' alt='The wide one'>");
    const QString small = QStringLiteral("<img src=small.png alt=Small>");
    const auto items = [&](const QString &text) {
        MarkdownSource::Options o = options();
        o.baseDirectory = m_dir.path();
        MarkdownSource source(text, o);
        source.paginate(content);
        return source.items();
    };
    const QList<MarkdownSource::Item> before = items(wide + QStringLiteral("\n\nText.\n\n") + small + u'\n');
    QCOMPARE(before.size(), 2);
    QCOMPARE(before[0].name, QStringLiteral("wide.png"));
    QCOMPARE(before[0].documentCaption, QStringLiteral("The wide one"));
    QCOMPARE(before[1].name, QStringLiteral("small.png"));
    QCOMPARE(before[1].documentCaption, QStringLiteral("Small"));
    const QList<MarkdownSource::Item> after = items(small + QStringLiteral("\n\nText.\n\n") + wide + u'\n');
    QCOMPARE(after.size(), 2);
    const auto hash = [](const MarkdownSource::Item &item) { return item.id.section(u'-', 2); };
    QVERIFY(hash(before[0]) != hash(before[1]));
    QCOMPARE(hash(after[1]), hash(before[0]));
    QCOMPARE(hash(after[0]), hash(before[1]));
}

void TestPrintFigures::itemsAndIds()
{
    const QString picture = QStringLiteral("![Profile of the climb](small.png)");
    const QString text = QStringLiteral("# Field notes\n\nSome text with ![an inline one](small.png) in it.\n\n") + picture
                         + QStringLiteral("\n\n```mermaid\n---\ntitle: Route plan\n---\nflowchart LR\n  Hut --> Ridge\n```\n\n")
                         + table(3, 2) + QStringLiteral("\n|  | x |\n|---|---|\n| 1 | 2 |\n");
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    MarkdownSource source(text, o);
    source.paginate(content);
    const QList<MarkdownSource::Item> items = source.items();
    QCOMPARE(items.size(), 4); // (Not the picture in the text.)
    QCOMPARE(items[0].kind, MarkdownSource::Item::Kind::Picture);
    // A picture's: of its address and which picture with it it is (the
    // inline one is not a figure), not of its description.
    QCOMPARE(items[0].id, QStringLiteral("figure-1-") + shaStart(QStringLiteral("picture\nsmall.png\n1")));
    QCOMPARE(items[0].name, QStringLiteral("small.png"));
    QCOMPARE(items[0].documentCaption, QStringLiteral("Profile of the climb"));
    QCOMPARE(items[1].kind, MarkdownSource::Item::Kind::Diagram);
    QVERIFY(items[1].id.startsWith(QLatin1String("figure-2-")));
    QCOMPARE(items[1].name, QStringLiteral("Route plan"));
    QCOMPARE(items[1].documentCaption, QStringLiteral("Route plan"));
    QCOMPARE(items[2].kind, MarkdownSource::Item::Kind::Table);
    QVERIFY(items[2].id.startsWith(QLatin1String("table-1-")));
    QCOMPARE(items[2].name, QStringLiteral("Run"));
    QCOMPARE(items[3].name, QStringLiteral("Table")); // (Its first header cell is empty.)
    for (const MarkdownSource::Item &item : items) {
        QCOMPARE(item.page, pageOfLine(source, item.firstLine));
        QVERIFY(!item.summary.isEmpty());
        QVERIFY(item.rect.isValid());
        QCOMPARE(item.number, 0);
    }
    QCOMPARE(items[0].summary, QStringLiteral("left · %1%").arg(qRound(100 * items[0].rect.width() / source.columnWidth())));
    QCOMPARE(items[2].summary, QStringLiteral("fits"));
    // The same after laying out again, on other paper too, and in another
    // source of the same text (another session).
    source.paginate(QSizeF(400, 500));
    source.paginate(content);
    MarkdownSource again(text, o);
    again.paginate(content);
    for (int i = 0; i < items.size(); ++i) {
        QCOMPARE(source.items()[i].id, items[i].id);
        QCOMPARE(again.items()[i].id, items[i].id);
        QCOMPARE(again.items()[i].summary, items[i].summary);
        QCOMPARE(again.items()[i].page, items[i].page);
    }
}

// Choices are found by id; when text before the item changed its place, by
// its kind and source if that is the only such item.
void TestPrintFigures::itemsKeepTheirChoices()
{
    const QString text = table(3, 2) + u'\n' + table(4, 2, QStringLiteral("other"));
    MarkdownSource::Options o = options();
    o.numberFigures = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    ItemChoices off = choice(source, 1);
    off.number = false;
    relayout(source, o, {off});
    QCOMPARE(source.items()[0].number, 1);
    QCOMPARE(source.items()[1].number, 0);
    // A table added before both: the second is the third now, its choice kept.
    const QString more = table(2, 1, QStringLiteral("new")) + u'\n' + text;
    o.items = {off};
    MarkdownSource moved(more, o);
    moved.paginate(content);
    QVERIFY(moved.items()[2].id != off.id);
    QCOMPARE(moved.items()[2].number, 0);
    QCOMPARE(moved.items()[1].number, 2);
    // An unknown id is ignored.
    ItemChoices unknown;
    unknown.id = QStringLiteral("table-9-00000000");
    unknown.number = false;
    o.items = {unknown};
    MarkdownSource plain(text, o);
    plain.paginate(content);
    QCOMPARE(plain.items()[1].number, 2);
}

// "Figure N." and "Table N." in bold, then the caption: a picture's
// description (a diagram's title), else the item's own; under a figure,
// over a table, in the caption size.
void TestPrintFigures::numbersAndCaptions()
{
    const QString text = QStringLiteral("![First view](wide.png)\n\nText.\n\n![Second view](small.png)\n\n") + table(3, 2);
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    o.captions = false;
    MarkdownSource plain(text, o);
    plain.paginate(content);
    o.numberFigures = true;
    o.captions = true;
    MarkdownSource numbered(text, o);
    numbered.paginate(content);
    const QList<MarkdownSource::Item> items = numbered.items();
    QCOMPARE(items[0].number, 1);
    QCOMPARE(items[1].number, 2);
    QCOMPARE(items[2].number, 1);
    QCOMPARE(items[0].caption, QStringLiteral("First view"));
    QCOMPARE(items[2].caption, QString()); // (Markdown has no table captions.)
    // Taller by the caption (about a line of 9.9 pt text), the picture as it was.
    const auto heightOf = [](const MarkdownSource &s, int item) {
        for (const MarkdownSource::Placed &p : s.pageContents(0)) {
            if (p.item == item)
                return p.height;
        }
        return 0.0;
    };
    for (int i = 0; i < 2; ++i) {
        const qreal grown = heightOf(numbered, i) - heightOf(plain, i);
        QVERIFY2(grown > 8 && grown < 30, qPrintable(QStringLiteral("%1: %2").arg(i).arg(grown)));
    }
    // (A table's takes the room over it, and a little more.)
    QVERIFY(heightOf(numbered, 2) >= heightOf(plain, 2));
    QCOMPARE(numbered.items()[0].rect.width(), plain.items()[0].rect.width());
    // The caption is under the picture, inside the figure's box (which takes
    // it in): ink in the box's last line, from its left, where the picture
    // alone has none.
    const QImage page = renderPage(letter(), DocumentInfo(), numbered, 0, 612);
    const QRectF figure = items[0].rect.translated(72, 72);
    const QRectF pictureOnly = plain.items()[0].rect.translated(72, 72);
    const QRectF captionLine(figure.left(), pictureOnly.bottom() + 2, 60, figure.bottom() - pictureOnly.bottom() - 2);
    QVERIFY(captionLine.height() > 6);
    QVERIFY(hasInk(page, captionLine.toRect()));
    const QImage before = renderPage(letter(), DocumentInfo(), plain, 0, 612);
    QVERIFY(!hasInk(before, QRectF(pictureOnly.left(), pictureOnly.bottom() + 2, 60, 6).toRect()));
    // The table's is over it.
    const QRectF over = QRectF(numbered.items()[2].rect.left() + 72, numbered.items()[2].rect.top() + 72,
                               numbered.items()[2].rect.width(), 12);
    QVERIFY(hasInk(page, over.toRect()));
    QVERIFY(!hasInk(before, QRectF(plain.items()[2].rect.translated(72, 72).topLeft(), QSizeF(over.width(), 5)).toRect()));
    saveScreenshot(numbered, 0, QStringLiteral("captions"));

    // Its own: not numbered (the next is Figure 1 then), another caption.
    ItemChoices first = choice(numbered, 0);
    first.number = false;
    ItemChoices second = choice(numbered, 1);
    second.caption = QStringLiteral("A caption of its own");
    ItemChoices tableCaption = choice(numbered, 2);
    tableCaption.caption = QStringLiteral("All metrics for each run.");
    relayout(numbered, o, {first, second, tableCaption});
    QCOMPARE(numbered.items()[0].number, 0);
    QCOMPARE(numbered.items()[1].number, 1);
    QCOMPARE(numbered.items()[1].caption, QStringLiteral("A caption of its own"));
    QCOMPARE(numbered.items()[2].caption, QStringLiteral("All metrics for each run."));
    // No captions from descriptions: the label alone.
    o.captions = false;
    o.items = {};
    MarkdownSource none(text, o);
    none.paginate(content);
    QCOMPARE(none.items()[0].caption, QString());
    QVERIFY(heightOf(none, 0) > heightOf(plain, 0) + 8);
}

// Width: as fitted (or as in the Visual view), a part of the line, the
// whole line; alignment when not wrapped.
void TestPrintFigures::figureWidths()
{
    const QString text = QStringLiteral("![Small](small.png)\n");
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    MarkdownSource source(text, o);
    source.paginate(content);
    const qreal column = source.columnWidth();
    // Its own size: 200 pixels, 150 points.
    QVERIFY(qAbs(source.items()[0].rect.width() - 150) < 4);
    QCOMPARE(source.items()[0].rect.left(), 0.0);
    ItemChoices c = choice(source, 0);
    c.width = FigureWidth::Percent;
    c.widthPercent = 60;
    c.align = ItemAlign::Centre;
    relayout(source, o, {c});
    QVERIFY(qAbs(source.items()[0].rect.width() - column * 0.6) < 1.5);
    QVERIFY(qAbs(source.items()[0].rect.center().x() - column / 2) < 1.5);
    QCOMPARE(source.items()[0].summary, QStringLiteral("centred · 60%"));
    c.width = FigureWidth::Full;
    c.align = ItemAlign::Right;
    relayout(source, o, {c});
    QVERIFY(qAbs(source.items()[0].rect.width() - column) < 1.5);
    QCOMPARE(source.items()[0].summary, QStringLiteral("right · full"));
    c.width = FigureWidth::Automatic;
    relayout(source, o, {c});
    QVERIFY(qAbs(source.items()[0].rect.right() - column) < 1.5);
}

// A picture the user made smaller in the Visual view prints so.
void TestPrintFigures::figureSizedInVisual()
{
    const QString picture = QStringLiteral("![Wide](wide.png)");
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    MarkdownSource source(picture + u'\n', o);
    source.paginate(content);
    const qreal fitted = source.items()[0].rect.width();
    QVERIFY(qAbs(fitted - source.columnWidth()) < 1.5);
    o.figureScales.insert(figures::pictureId(QStringLiteral("wide.png")), {{1, 0.5}});
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(qAbs(source.items()[0].rect.width() - fitted / 2) < 1.5);
    // The one in a foldable section, closed in the source, is the second of
    // that file: the summary has the first.
    o.figureScales = {{figures::pictureId(QStringLiteral("wide.png")), {{1, 0.8}, {2, 0.5}, {3, 0.7}}}};
    MarkdownSource section(QStringLiteral("<details>\n<summary><img src=\"wide.png\"> S</summary>\n\n") + picture
                               + QStringLiteral("\n\n</details>\n\n") + picture + u'\n',
                           o);
    section.paginate(content);
    QCOMPARE(section.items().size(), 2);
    QVERIFY(qAbs(section.items()[0].rect.width() - fitted * 0.5) < 1.5);
    QVERIFY(qAbs(section.items()[1].rect.width() - fitted * 0.7) < 1.5);
}

// A diagram wider than the column shrinks to it on paper (the Visual view
// keeps its text from getting small and scrolls it sideways; a page cannot).
void TestPrintFigures::wideDiagramFitsThePage()
{
    const QString text = QStringLiteral(
        "```mermaid\nflowchart TD\n  S[State s] --> E[Shared encoder]\n  E --> P[Policy prediction p]\n"
        "  E --> V[Value prediction v]\n  T[MCTS policy target] --> CE[Cross-entropy]\n  P --> CE\n"
        "  V --> SE[Squared error]\n  R[Observed return target] --> SE\n  CE --> L[Weighted total loss]\n"
        "  SE --> L\n  L2[L2 parameter penalty] --> L\n```\n");
    MarkdownSource::Options o = options();
    MarkdownSource source(text, o);
    source.paginate(content);
    QCOMPARE(source.items().size(), 1);
    const QRectF rect = source.items()[0].rect;
    QVERIFY(rect.width() > source.columnWidth() / 2);
    QVERIFY2(rect.width() <= source.columnWidth() + 0.5,
             qPrintable(QStringLiteral("%1 > %2").arg(rect.width()).arg(source.columnWidth())));
}

// Top of the page: at the top of the next one (the text after it filling
// this one); bottom: at the foot of this one, the text after it above it.
void TestPrintFigures::figureAtTopOrBottom()
{
    const QString text = paragraphs(2, 60) + QStringLiteral("![Wide](wide.png)\n\nRight after the picture.\n\n")
                         + paragraphs(8, 60, 10);
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    MarkdownSource source(text, o);
    source.paginate(content);
    ItemChoices top = choice(source, 0);
    top.where = FigurePlace::Top;
    relayout(source, o, {top});
    const int after = lineOf(text, QStringLiteral("Right after"));
    QCOMPARE(source.items()[0].page, 1);
    QCOMPARE(source.items()[0].rect.top(), 0.0);
    QVERIFY(source.items()[0].moved);
    QCOMPARE(pageOfLine(source, after), 0);
    QCOMPARE(source.items()[0].summary, QStringLiteral("top · full"));
    saveScreenshot(source, 1, QStringLiteral("figure-top"));
    // At the top already: it stays (and has not moved).
    MarkdownSource first(QStringLiteral("![Wide](wide.png)\n\n") + paragraphs(3), o);
    first.paginate(content);
    ItemChoices top0 = choice(first, 0);
    top0.where = FigurePlace::Top;
    relayout(first, o, {top0});
    QCOMPARE(first.items()[0].page, 0);
    QVERIFY(!first.items()[0].moved);

    ItemChoices bottom = top;
    bottom.where = FigurePlace::Bottom;
    relayout(source, o, {bottom});
    QCOMPARE(source.items()[0].page, 0);
    const QList<MarkdownSource::Placed> page = source.pageContents(0);
    const auto it = std::find_if(page.begin(), page.end(), [](const auto &p) { return p.item == 0; });
    QVERIFY(it != page.end());
    QVERIFY(it->bottom);
    QVERIFY(it->top + it->height > content.height() - 1);
    QVERIFY(it->top + it->height <= content.height() + 0.01);
    // The text after it is above it on the page.
    QCOMPARE(pageOfLine(source, after), 0);
    for (const MarkdownSource::Placed &p : page) {
        if (!p.bottom)
            QVERIFY(p.top + p.height <= it->top + 0.5);
    }
    saveScreenshot(source, 0, QStringLiteral("figure-bottom"));
}

// On its own page: after the page its place is on, the text going on.
void TestPrintFigures::figureOnItsOwnPage()
{
    const QString text = paragraphs(2) + QStringLiteral("![Wide](wide.png)\n\nRight after the picture.\n\n") + paragraphs(10, 60, 10);
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    MarkdownSource source(text, o);
    source.paginate(content);
    ItemChoices own = choice(source, 0);
    own.where = FigurePlace::OwnPage;
    relayout(source, o, {own});
    QCOMPARE(source.items()[0].page, 1);
    QCOMPARE(source.pageContents(1).size(), 1);
    QCOMPARE(source.pageContents(1).first().item, 0);
    QVERIFY(source.items()[0].moved);
    QCOMPARE(source.items()[0].summary, QStringLiteral("own page · full"));
    QCOMPARE(pageOfLine(source, lineOf(text, QStringLiteral("Right after"))), 0);
    QCOMPARE(pageOfLine(source, lineOf(text, QStringLiteral("p19w0"))), 2);
}

// A narrow picture: on the right, the text beside it narrower down to its
// bottom, a paragraph that goes on below it at the column's width.
void TestPrintFigures::textBesideNarrowPicture()
{
    const QString text = QStringLiteral("# Field notes\n\nThe route, with the profile of the climb on the right.\n\n"
                                        "![Elevation profile of the climb](profile.png)\n\n")
                         + paragraphs(4, 45) + paragraph(50, 400) + QStringLiteral("\n\nAfter.\n");
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    o.numberFigures = true;
    MarkdownSource off(text, o);
    off.paginate(content);
    QVERIFY(!hasBeside(off));
    o.wrapNarrow = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    const qreal column = source.columnWidth();
    const MarkdownSource::Item figure = source.items()[0];
    QVERIFY(figure.summary.startsWith(QStringLiteral("wrap · ")));
    QCOMPARE(figure.page, 0);
    QVERIFY(qAbs(figure.rect.right() - column) < 1); // On the right.
    const QList<MarkdownSource::Placed> page = source.pageContents(0);
    QList<MarkdownSource::Placed> beside;
    for (const MarkdownSource::Placed &p : page) {
        if (p.beside)
            beside.append(p);
    }
    QVERIFY(beside.size() >= 4);
    for (const MarkdownSource::Placed &p : beside) {
        QCOMPARE(p.left, 0.0);
        QVERIFY(p.width < column - figure.rect.width() - 8);
        QVERIFY(p.top < figure.rect.bottom() + 20); // (Beside its caption too.)
    }
    // The long paragraph: begun beside it, its rest below at the full width.
    const int longLine = lineOf(text, QStringLiteral("p50w0"));
    QVERIFY(std::any_of(beside.begin(), beside.end(), [&](const auto &p) { return p.firstLine == longLine && !p.whole; }));
    const auto rest = std::find_if(page.begin(), page.end(),
                                   [&](const auto &p) { return !p.beside && p.firstLine == longLine; });
    QVERIFY(rest != page.end());
    QVERIFY(qAbs(rest->width - column) < 1);
    QVERIFY(rest->top >= figure.rect.top() + 100);
    // Nothing of the text under the picture.
    const QImage image = renderPage(letter(), DocumentInfo(), source, 0, 612);
    const QRectF gapBeside(72 + beside.first().width + 2, 72 + figure.rect.top() + 4,
                           figure.rect.left() - beside.first().width - 4, figure.rect.height() - 8);
    QVERIFY(!hasInk(image, gapBeside.toRect()));
    saveScreenshot(source, 0, QStringLiteral("wrap"));

    // On the left, if asked.
    ItemChoices left = choice(source, 0);
    left.around = TextAround::WrapLeft;
    relayout(source, o, {left});
    QCOMPARE(source.items()[0].rect.left(), 0.0);
    for (const MarkdownSource::Placed &p : source.pageContents(0)) {
        if (p.beside)
            QVERIFY(p.left > source.items()[0].rect.right());
    }
    // Not wrapped, if asked: the text under it.
    ItemChoices none = left;
    none.around = TextAround::None;
    relayout(source, o, {none});
    QVERIFY(!hasBeside(source));
}

// Printed text has straight right edges only if asked, also beside a picture
// and in the paragraph that goes on under it; captions never have.
void TestPrintFigures::justifiedText()
{
    QString words;
    for (int i = 0; i < 9; ++i)
        words += QStringLiteral("Typographical considerations notwithstanding, readability improves considerably when neither "
                                "the letterspacing nor the interword spacing of a paragraph attracts attention. ");
    const QString text = QStringLiteral("![%1](profile.png)\n\n").arg(words.left(170)) + words.trimmed()
                         + QStringLiteral("\n\n") + words.trimmed() + u'\n';
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    o.wrapNarrow = true;
    QVERIFY(!o.justifyText);
    MarkdownSource source(text, o);
    // Of the lines of text on the first page, how many reach the right edge
    // of what they are in; -1 if there is no text beside the picture or none
    // under it.
    const auto straight = [&] {
        source.paginate(content);
        const QImage page = renderPage(letter(), DocumentInfo(), source, 0, 4 * 612);
        int lines = 0, reach = 0;
        bool beside = false, below = false;
        for (const MarkdownSource::Placed &p : source.pageContents(0)) {
            if (p.item >= 0 || p.kind != md::RowKind::Normal)
                continue;
            (p.beside ? beside : below) = true;
            const int left = qRound(4 * (72 + p.left)), edge = qRound(4 * (72 + p.left + p.width));
            int last = -1; // The rightmost ink of the line.
            for (int y = qRound(4 * (72 + p.top)); y < qRound(4 * (72 + p.top + p.height)); ++y) {
                int ink = -1;
                for (int x = left; x < edge + 16; ++x)
                    ink = qGray(page.pixel(x, y)) < 128 ? x : ink;
                if (ink < 0 && last >= 0) {
                    ++lines;
                    reach += last > edge - 8; // (Two points.)
                }
                last = ink < 0 ? -1 : qMax(last, ink);
            }
        }
        return beside && below && lines > 20 ? 100 * reach / lines : -1;
    };
    const auto captionOf = [&] {
        // (The end of the item, under the picture.)
        const QRectF figure = source.items()[0].rect;
        const QImage page = renderPage(letter(), DocumentInfo(), source, 0, 612);
        return page.copy(QRectF(72 + figure.left(), 72 + figure.bottom() - 60, figure.width(), 58).toRect());
    };
    const int ragged = straight();
    QVERIFY2(ragged >= 0 && ragged < 40, qPrintable(QString::number(ragged)));
    const QImage caption = captionOf();
    QVERIFY(hasInk(caption, caption.rect()));
    o.justifyText = true;
    source.setOptions(o);
    const int justified = straight();
    QVERIFY2(justified > 85, qPrintable(QString::number(justified)));
    saveScreenshot(source, 0, QStringLiteral("justified"));
    QCOMPARE(captionOf(), caption);
    // Not carried over: back to how it was.
    o.justifyText = false;
    source.setOptions(o);
    QCOMPARE(straight(), ragged);
}

void TestPrintFigures::noWrapInTwoColumns()
{
    const QString text = QStringLiteral("![Thin](small.png)\n\n") + paragraphs(4, 40);
    MarkdownSource::Options o = options(2);
    o.baseDirectory = m_dir.path();
    o.wrapNarrow = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    QVERIFY(!hasBeside(source));
    QVERIFY(!source.items()[0].summary.startsWith(QLatin1String("wrap")));
}

// A picture that does not fit the room left: up to 15% smaller to stay,
// else on the next page.
void TestPrintFigures::pictureShrinksToStay()
{
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    bool shrunk = false;
    bool movedOn = false;
    for (int words = 10; words <= 600 && !(shrunk && movedOn); words += 15) {
        const QString text = QStringLiteral("# Title\n\n") + paragraph(1, words) + QStringLiteral("\n\n![Tall](tall.png)\n");
        MarkdownSource source(text, o);
        source.paginate(content);
        const MarkdownSource::Item item = source.items()[0];
        const QList<MarkdownSource::Placed> pictures = placedOf(source, item.page, md::RowKind::Picture);
        QCOMPARE(pictures.size(), 1);
        const MarkdownSource::Placed p = pictures.first();
        QVERIFY(p.scale >= MarkdownSource::leastShrink - 0.01);
        QVERIFY(p.top + p.height <= content.height() + 0.01);
        if (item.page == 0 && p.scale < 0.99) {
            if (!shrunk)
                saveScreenshot(source, 0, QStringLiteral("shrink-to-stay"));
            shrunk = true;
        }
        if (item.page == 1)
            movedOn = true;
    }
    QVERIFY(shrunk);
    QVERIFY(movedOn);
}

// Not numbered, a picture that does not fit waits for the next page with
// the text after it (as before: nothing could say where it went).
void TestPrintFigures::unnumberedPictureKeepsItsPlace()
{
    const QString text = paragraphs(5, 70) + QStringLiteral("![Wide](wide.png)\n\nAfter the picture.\n");
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    MarkdownSource source(text, o);
    source.paginate(content);
    QCOMPARE(source.items()[0].page, 1);
    QCOMPARE(pageOfLine(source, lineOf(text, QStringLiteral("After the picture"))), 1);
    // Numbered, the text after it fills the page.
    o.numberFigures = true;
    MarkdownSource numbered(text, o);
    numbered.paginate(content);
    QCOMPARE(numbered.items()[0].page, 1);
    QCOMPARE(pageOfLine(numbered, lineOf(text, QStringLiteral("After the picture"))), 0);
    QVERIFY(numbered.items()[0].moved);
}

// "(Figure N)" at the end of the paragraph before a numbered item that
// went elsewhere; not for one in its place, nor a table that only goes on
// on the next page.
// A numbered figure that moves on to the next page and leaves less than two
// lines of room there: the page ends at the same place in the text, the
// figure placed, and the layout goes on (it stopped there, the rest of the
// document left out).
void TestPrintFigures::movedFigureKeepsTheRest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    int lost = 0;
    QStringList cases;
    for (int height = 700; height <= 1200; height += 20) {
        const QString name = QStringLiteral("p%1.png").arg(height);
        makePicture(dir.path(), name, 400, height);
        for (const bool caption : {false, true}) {
            const QString text = paragraphs(3, 160) + QStringLiteral("![%1](%2)\n\n").arg(caption ? QStringLiteral("A view") : QString(), name)
                                 + paragraphs(6, 160, 10) + QStringLiteral("The last line.\n");
            MarkdownSource::Options o = options();
            o.baseDirectory = dir.path();
            o.numberFigures = true;
            MarkdownSource source(text, o);
            source.paginate(content);
            if (pageOfLine(source, lineOf(text, QStringLiteral("The last line."))) < 0) {
                ++lost;
                cases.append(QStringLiteral("%1 px%2").arg(height).arg(caption ? QStringLiteral(" captioned") : QString()));
            }
        }
    }
    QVERIFY2(lost == 0, qPrintable(cases.join(QStringLiteral(", "))));
}

void TestPrintFigures::mentionsOnlyMovedItems()
{
    const QString text = QStringLiteral("# Summit day\n\n") + paragraphs(4, 70)
                         + QStringLiteral("The last stretch follows the summit ridge to the valley.\n\n"
                                          "![View from the summit, looking north.](wide.png)\n\n")
                         + paragraphs(4, 70, 10) + QStringLiteral("Before the small one.\n\n![Small](small.png)\n\n")
                         + QStringLiteral("Before the table.\n\n") + table(3, 60);
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    o.numberFigures = true;
    o.mentionMoved = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    const QList<MarkdownSource::Item> items = source.items();
    QVERIFY(items[0].moved);
    QVERIFY(!items[1].moved);
    QVERIFY(!items[2].moved);
    const QList<std::pair<int, QString>> mentions = source.mentions();
    QCOMPARE(mentions.size(), 1);
    QCOMPARE(mentions.first().first, lineOf(text, QStringLiteral("The last stretch")));
    QCOMPARE(mentions.first().second, QStringLiteral(" (Figure 1)"));
    QVERIFY(source.renderedTexts().join(u'\n').contains(QStringLiteral("to the valley. (Figure 1)")));
    QCOMPARE(pageOfLine(source, lineOf(text, QStringLiteral("The last stretch"))), items[0].page - 1);
    saveScreenshot(source, items[0].page - 1, QStringLiteral("mention"));
    saveScreenshot(source, items[0].page, QStringLiteral("mention"));
    // Off: none.
    o.mentionMoved = false;
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(source.mentions().isEmpty());
    QVERIFY(!source.renderedTexts().join(u'\n').contains(QStringLiteral("(Figure 1)")));
    // A table on its own sideways page has moved.
    o.mentionMoved = true;
    MarkdownSource wide(QStringLiteral("Before the table.\n\n") + table(26, 3, QStringLiteral("valuable")) + QStringLiteral("\nAfter.\n"), o);
    wide.paginate(content);
    QVERIFY(wide.items()[0].sideways);
    QCOMPARE(wide.mentions().size(), 1);
    QCOMPARE(wide.mentions().first().second, QStringLiteral(" (Table 1)"));
}

// (a) A table that fits the line: as it is, at the left.
void TestPrintFigures::tableFits()
{
    MarkdownSource source(QStringLiteral("Text.\n\n") + table(3, 3), options());
    source.paginate(content);
    const MarkdownSource::Item item = source.items()[0];
    QCOMPARE(item.summary, QStringLiteral("fits"));
    QCOMPARE(item.rect.left(), 0.0);
    QVERIFY(item.rect.width() < content.width() / 2);
    QCOMPARE(placedOf(source, 0, md::RowKind::Table).first().scale, 1.0);
}

// (b) Wider than the line: into the side margins, centred on the page, no
// nearer the paper's edge than 1 cm (or what the printer needs).
void TestPrintFigures::tableIntoMargins()
{
    MarkdownSource::Options o = options();
    // The fewest columns wider than the line, each cell on one line.
    const auto widthOf = [&](int columns) {
        MarkdownSource probe(table(columns, 3, QStringLiteral("valuable")), o);
        probe.paginate(content);
        return probe.items()[0].rect.width();
    };
    int columns = 4;
    while (widthOf(columns) <= content.width() + 5 && columns < 20)
        ++columns;
    const QString text = table(columns, 3, QStringLiteral("valuable"));
    MarkdownSource source(text, o);
    source.paginate(content);
    const MarkdownSource::Item item = source.items()[0];
    const qreal edge = 72 - 28.3465;
    QVERIFY2(item.rect.width() > content.width() && item.rect.width() <= content.width() + 2 * edge + 0.5,
             qPrintable(QString::number(item.rect.width())));
    QCOMPARE(item.summary, QStringLiteral("margins"));
    QVERIFY(item.rect.left() < 0);
    QVERIFY(qAbs(item.rect.center().x() - content.width() / 2) < 1); // The page's middle.
    QVERIFY(item.rect.left() >= -edge - 0.5);
    QCOMPARE(placedOf(source, 0, md::RowKind::Table).first().scale, 1.0);
    // Drawn there: ink left of the content area, none nearer the edge than 1 cm.
    const QImage page = renderPage(letter(), DocumentInfo(), source, 0, 612);
    const int y = qRound(72 + item.rect.top() + item.rect.height() / 2);
    QVERIFY(hasInk(page, QRect(qRound(72 + item.rect.left()), y - 20, 20, 40)));
    QVERIFY(!hasInk(page, QRect(0, 0, 27, 792)));
    QVERIFY(!hasInk(page, QRect(612 - 27, 0, 27, 792)));
    saveScreenshot(source, 0, QStringLiteral("table-margins"));
    // A printer that cannot print that near the edge: less room.
    o.printerMargins = QMarginsF(54, 54, 54, 54);
    MarkdownSource printer(text, o);
    printer.paginate(content);
    QVERIFY(printer.items()[0].rect.left() >= -18 - 0.5);
    QVERIFY(printer.items()[0].rect.width() <= content.width() + 36 + 0.5);
    // Not into the margins: smaller in the line.
    o.printerMargins = {};
    MarkdownSource keep(text, o);
    keep.paginate(content);
    ItemChoices c = choice(keep, 0);
    c.growIntoMargins = false;
    relayout(keep, o, {c});
    QVERIFY(keep.items()[0].rect.width() <= content.width() + 0.5);
    QCOMPARE(keep.items()[0].rect.left(), 0.0);
    QVERIFY(keep.items()[0].summary.endsWith(QLatin1String(" pt")));
}

// (c) Wider than that: smaller text, evenly, each cell still on one line,
// down to the smallest table text (7 pt).
void TestPrintFigures::tableSmallerNotWrapped()
{
    MarkdownSource::Options o = options();
    const QString text = table(9, 4, QStringLiteral("long value"));
    MarkdownSource source(text, o);
    source.paginate(content);
    const MarkdownSource::Item item = source.items()[0];
    const QList<MarkdownSource::Placed> placed = placedOf(source, 0, md::RowKind::Table);
    QCOMPARE(placed.size(), 1);
    const qreal scale = placed.first().scale;
    const TextSizes sizes = o.sizes.resolved();
    QVERIFY2(scale < 1 && scale * sizes.table >= sizes.smallestTable - 0.01, qPrintable(QString::number(scale)));
    QVERIFY(qAbs(item.rect.width() - (content.width() + 2 * (72 - 28.3465))) < 1); // The room it has.
    QVERIFY(item.summary.endsWith(QStringLiteral(" pt · margins")));
    // One line a cell: as high (at its scale) as the same table of short cells.
    MarkdownSource shortCells(table(9, 4, QStringLiteral("v")), o);
    shortCells.paginate(content);
    const qreal one = placedOf(shortCells, 0, md::RowKind::Table).first().height;
    QVERIFY2(qAbs(placed.first().height / scale - one) < 3, qPrintable(QStringLiteral("%1 %2").arg(placed.first().height / scale).arg(one)));
    saveScreenshot(source, 0, QStringLiteral("table-smaller"));
}

// (d) Too wide even at the smallest text: a sideways page of its own,
// centred, 1 cm side margins, its rows going on to more such pages.
void TestPrintFigures::tableSideways()
{
    MarkdownSource::Options o = options();
    // The fewest columns too wide for the margins at 7 pt.
    const auto tableText = [](int columns) {
        return QStringLiteral("Before.\n\n") + table(columns, 40, QStringLiteral("long value")) + QStringLiteral("\nAfter.\n");
    };
    int columns = 8;
    for (; columns < 20; ++columns) {
        MarkdownSource probe(tableText(columns), o);
        probe.paginate(content);
        if (probe.items()[0].sideways)
            break;
    }
    const QString text = tableText(columns);
    MarkdownSource source(text, o);
    source.paginate(content);
    const MarkdownSource::Item item = source.items()[0];
    QVERIFY(item.sideways);
    QVERIFY(item.summary.startsWith(QLatin1String("own sideways page")));
    QCOMPARE(item.page, 1);
    QVERIFY(source.isSideways(1));
    QVERIFY(!source.isSideways(0));
    QCOMPARE(source.sidewaysSize(), QSizeF(792 - 2 * 28.3465, 612 - 144));
    QCOMPARE(*source.sidewaysMargins(1), QMarginsF(28.3465, 72, 28.3465, 72));
    // The text after it goes on on the page before.
    QCOMPARE(pageOfLine(source, lineOf(text, QStringLiteral("After."))), 0);
    // In the middle, as wide as it is (smaller if it must).
    QVERIFY(item.rect.width() <= source.sidewaysSize().width() + 0.5);
    QVERIFY(qAbs(item.rect.center().x() - source.sidewaysSize().width() / 2) < 1);
    // 40 rows: on to a second sideways page, under its header again.
    QVERIFY(source.isSideways(2));
    const QList<MarkdownSource::Placed> second = source.pageContents(2);
    QCOMPARE(second.size(), 1);
    QVERIFY(second.first().repeatHeader);
    // The preview: a page lying on its side.
    const QImage page = renderPage(letter(), DocumentInfo(), source, 1, 792);
    QCOMPARE(page.size(), QSize(792, 612));
    QVERIFY(hasInk(page, QRect(qRound(28.35 + item.rect.left()), 72 + 10, 20, 100)));
    saveScreenshot(source, 1, QStringLiteral("table-sideways"));
    // Chosen for a table that would fit.
    MarkdownSource small(table(3, 3), o);
    small.paginate(content);
    ItemChoices c = choice(small, 0);
    c.fit = TableFit::Sideways;
    relayout(small, o, {c});
    QVERIFY(small.items()[0].sideways);
    QCOMPARE(small.pageCount(), 1); // (No page is left empty for its place.)
    QVERIFY(small.isSideways(0));
}

// (e) Too wide even sideways: its columns over pages, the first column on each.
void TestPrintFigures::tableSplitByColumns()
{
    MarkdownSource::Options o = options();
    const QString text = table(40, 5, QStringLiteral("long value")) + QStringLiteral("\nAfter.\n");
    MarkdownSource source(text, o);
    source.paginate(content);
    const MarkdownSource::Item item = source.items()[0];
    QVERIFY(item.summary.startsWith(QLatin1String("split over ")));
    QVERIFY(item.sideways);
    int pages = 0;
    for (int page = 0; page < source.pageCount(); ++page) {
        if (!source.isSideways(page))
            continue;
        ++pages;
        const QList<MarkdownSource::Placed> placed = source.pageContents(page);
        QCOMPARE(placed.size(), 1);
        QVERIFY(placed.first().width <= source.sidewaysSize().width() + 0.5);
        // The first column ("Run 1") on each: ink at the left of the table.
        const QImage image = renderPage(letter(), DocumentInfo(), source, page, 792);
        QVERIFY(hasInk(image, QRectF(28.35 + placed.first().left + 2, 72 + placed.first().top + 20, 20, 30).toRect()));
        if (pages == 2)
            saveScreenshot(source, page, QStringLiteral("table-split"));
    }
    QVERIFY(pages >= 2);
    QCOMPARE(item.summary.mid(11, QString::number(pages).size()), QString::number(pages));
    // Split chosen: on pages as the others, at its size.
    ItemChoices c = choice(source, 0);
    c.fit = TableFit::Split;
    relayout(source, o, {c});
    QVERIFY(!source.items()[0].sideways);
    for (int page = 0; page < source.pageCount(); ++page)
        QVERIFY(!source.isSideways(page));
    QVERIFY(source.pageCount() >= 4);
}

// A column too wide for a page even beside the first alone (long values
// with no spaces): narrower, its text wrapped (long words broken), so that
// every slice fits its page; the whole value is still printed.
void TestPrintFigures::tableSplitWrapsLongCells()
{
    MarkdownSource::Options o = options();
    const QString value = QStringLiteral("abcdefghij").repeated(300);
    const QString text = QStringLiteral("| Key | Value |\n|---|---|\n| k1 | ") + value + QStringLiteral(" |\n| k2 | ") + value
                         + QStringLiteral(" |\n\nAfter.\n");
    for (const bool chosen : {false, true}) {
        MarkdownSource source(text, o);
        source.paginate(content);
        if (chosen) {
            ItemChoices c = choice(source, 0);
            c.fit = TableFit::Split;
            relayout(source, o, {c});
        }
        const MarkdownSource::Item item = source.items()[0];
        QVERIFY2(item.summary.startsWith(QLatin1String("split over ")), qPrintable(item.summary));
        int pieces = 0;
        for (int page = 0; page < source.pageCount(); ++page) {
            const qreal width = source.isSideways(page) ? source.sidewaysSize().width() : source.columnWidth();
            for (const MarkdownSource::Placed &placed : source.pageContents(page)) {
                if (placed.item != 0)
                    continue;
                ++pieces;
                QVERIFY2(placed.left >= -0.5 && placed.left + placed.width <= width + 0.5,
                         qPrintable(QStringLiteral("page %1: %2 + %3 on %4").arg(page).arg(placed.left).arg(placed.width).arg(width)));
            }
        }
        QVERIFY(pieces >= 1);
        // All of it, wrapped: many lines (two values of 3,000 letters, some
        // 15 lines each at 7 pt; on one line each it would be 3 lines).
        qreal height = 0;
        for (int page = 0; page < source.pageCount(); ++page) {
            for (const MarkdownSource::Placed &placed : source.pageContents(page))
                height += placed.item == 0 ? placed.height : 0;
        }
        QVERIFY2(height > 200, qPrintable(QString::number(height)));
    }
}

// Each table's own: alignment, equal columns, no header on the pages it
// goes on to, smallest text.
void TestPrintFigures::tableChoices()
{
    MarkdownSource::Options o = options();
    const QString text = paragraphs(6, 50) + table(4, 30, QStringLiteral("v"), QStringLiteral("A rather long first heading"));
    MarkdownSource source(text, o);
    source.paginate(content);
    QCOMPARE(source.items()[0].summary, QStringLiteral("fits"));
    const QList<MarkdownSource::Placed> continued = placedOf(source, 1, md::RowKind::Table);
    QCOMPARE(continued.size(), 1);
    QVERIFY(continued.first().repeatHeader);
    QVERIFY(!source.items()[0].moved); // (It only goes on.)
    const qreal width = source.items()[0].rect.width();
    ItemChoices c = choice(source, 0);
    c.align = ItemAlign::Centre;
    c.columnWidths = ColumnWidths::Equal;
    c.repeatHeader = false;
    relayout(source, o, {c});
    QVERIFY(source.items()[0].rect.width() > width + 20); // Each as wide as the first.
    QVERIFY(qAbs(source.items()[0].rect.center().x() - content.width() / 2) < 1);
    QVERIFY(!placedOf(source, 1, md::RowKind::Table).first().repeatHeader);
    // A smaller smallest text: smaller in the margins rather than sideways.
    const QString wide = table(16, 3, QStringLiteral("long value"));
    MarkdownSource sideways(wide, o);
    sideways.paginate(content);
    QVERIFY(sideways.items()[0].sideways);
    ItemChoices tiny = choice(sideways, 0);
    tiny.smallestText = 4;
    relayout(sideways, o, {tiny});
    QVERIFY(!sideways.items()[0].sideways);
    QVERIFY(sideways.items()[0].summary.endsWith(QStringLiteral("pt · margins")));
}

// In a PDF a sideways page is a landscape page; the other pages as they were.
void TestPrintFigures::sidewaysPdf()
{
    MarkdownSource source(QStringLiteral("Before.\n\n") + table(16, 3, QStringLiteral("long value")) + QStringLiteral("\nAfter.\n"),
                          options());
    source.paginate(content);
    QCOMPARE(source.pageCount(), 2);
    QVERIFY(source.isSideways(1));
    const QString path = m_dir.filePath(QStringLiteral("sideways.pdf"));
    {
        QPdfWriter writer(path);
        writer.setPageSize(QPageSize(QPageSize::Letter));
        writer.setPageOrientation(QPageLayout::Portrait);
        writer.setResolution(300);
        QVERIFY(printPages(writer, letter(), DocumentInfo(), source, {0, 1, 0}));
    }
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QString pdf = QString::fromLatin1(file.readAll());
    static const QRegularExpression box(QStringLiteral("/MediaBox \\[0 0 ([0-9.]+) ([0-9.]+)\\]"));
    QStringList boxes;
    for (auto it = box.globalMatch(pdf); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        boxes.append(QStringLiteral("%1x%2").arg(qRound(m.captured(1).toDouble())).arg(qRound(m.captured(2).toDouble())));
    }
    QCOMPARE(boxes, QStringList({QStringLiteral("612x792"), QStringLiteral("792x612"), QStringLiteral("612x792")}));
}

// "Own sideways page" for equations wider than the line.
void TestPrintFigures::sidewaysEquation()
{
    QString tex = QStringLiteral("x = ");
    for (int i = 0; i < 40; ++i)
        tex += QStringLiteral("a_{%1} + ").arg(i);
    tex += QStringLiteral("b");
    const QString text = QStringLiteral("Before.\n\n$$\n") + tex + QStringLiteral("\n$$\n\nAfter.\n");
    MarkdownSource::Options o = options();
    MarkdownSource shrunk(text, o);
    shrunk.paginate(content);
    while (shrunk.mathDrawing() > 0) {
        math::waitForSettled();
        shrunk.picturesArrived();
        shrunk.paginate(content);
    }
    QCOMPARE(shrunk.pageCount(), 1);
    o.sidewaysEquations = true;
    MarkdownSource sideways(text, o);
    sideways.paginate(content);
    while (sideways.mathDrawing() > 0) {
        math::waitForSettled();
        sideways.picturesArrived();
        sideways.paginate(content);
    }
    QCOMPARE(sideways.pageCount(), 2);
    QVERIFY(sideways.isSideways(1));
    QCOMPARE(pageOfLine(sideways, lineOf(text, QStringLiteral("After."))), 0);
}

// Footnotes at the foot of the page that first refers to each, under a
// short rule, in the footnote size; not again at the end.
void TestPrintFigures::footnotesAtPageFoot()
{
    const QString text = QStringLiteral("A claim.[^a]\n\n") + paragraphs(14, 70) + QStringLiteral("Another.[^b] And again.[^a]\n\n")
                         + paragraphs(3, 70, 20) + QStringLiteral("[^a]: The first note.\n\n[^b]: The second note.\n");
    MarkdownSource::Options o = options();
    MarkdownSource end(text, o);
    end.paginate(content);
    o.footnotesAtPageBottom = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    QList<std::pair<int, MarkdownSource::Placed>> notes;
    for (int page = 0; page < source.pageCount(); ++page) {
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (p.footnote)
                notes.append({page, p});
        }
    }
    QCOMPARE(notes.size(), 2);
    const QString once = notesOnce(source, 2);
    QVERIFY2(once.isEmpty(), qPrintable(once));
    QCOMPARE(notes[0].first, 0);
    QCOMPARE(notes[0].second.firstLine, lineOf(text, QStringLiteral("[^a]:")));
    QCOMPARE(notes[1].first, pageOfLine(source, lineOf(text, QStringLiteral("Another."))));
    QVERIFY(notes[1].first > 0);
    for (const auto &[page, p] : notes) {
        QVERIFY(p.whole);
        QVERIFY(p.top + p.height > content.height() - 2); // At the foot.
    }
    // Not where they are written.
    const QString printed = source.renderedTexts().join(u'\n');
    QVERIFY(!printed.contains(QStringLiteral("The first note.")));
    QVERIFY(end.renderedTexts().join(u'\n').contains(QStringLiteral("The first note.")));
    // The rule over them, short.
    const QImage page = renderPage(letter(), DocumentInfo(), source, 0, 612);
    const int ruleY = qRound(72 + notes[0].second.top) - 6;
    QVERIFY(hasInk(page, QRect(80, ruleY, 40, 6)) || hasInk(page, QRect(80, ruleY - 4, 40, 10)));
    QVERIFY(!hasInk(page, QRect(72 + 300, ruleY - 4, 100, 8)));
    saveScreenshot(source, 0, QStringLiteral("footnotes"));
}

// A footnote too long for the room left under the line that refers to it:
// its first lines there, the rest at the foot of the next page.
// A table on a page of its own (sideways, or its columns split over pages)
// that first refers to a footnote: the note at the foot of that page (only
// the reference to it printed).
void TestPrintFigures::footnotesOfTablesOnOwnPages()
{
    const QString text = QStringLiteral("Before.[^a]\n\n") + table(9, 30, QStringLiteral("a long value"), QStringLiteral("Run[^t]"))
                         + QStringLiteral("\nAfter.\n\n[^a]: The note before.\n\n[^t]: The table's own note.\n");
    for (const TableFit fit : {TableFit::Sideways, TableFit::Split}) {
        MarkdownSource::Options o = options();
        o.footnotesAtPageBottom = true;
        MarkdownSource source(text, o);
        source.paginate(content);
        ItemChoices c = choice(source, 0);
        c.fit = fit;
        relayout(source, o, {c});
        const MarkdownSource::Item item = source.items()[0];
        QVERIFY(item.page > 0);
        QCOMPARE(source.isSideways(item.page), fit == TableFit::Sideways);
        const qreal foot = fit == TableFit::Sideways ? source.sidewaysSize().height() : content.height();
        QList<std::pair<int, MarkdownSource::Placed>> notes;
        for (int page = 0; page < source.pageCount(); ++page) {
            for (const MarkdownSource::Placed &p : source.pageContents(page)) {
                if (p.footnote)
                    notes.append({page, p});
            }
        }
        QCOMPARE(notes.size(), 2);
        const QString once = notesOnce(source, 2);
        QVERIFY2(once.isEmpty(), qPrintable(once));
        QCOMPARE(notes[1].second.firstLine, lineOf(text, QStringLiteral("[^t]:")));
        QCOMPARE(notes[1].first, item.page);
        const MarkdownSource::Placed note = notes[1].second;
        QVERIFY(note.whole);
        QVERIFY(note.top + note.height > foot - 2); // At the foot,
        // under the table's part on that page.
        for (const MarkdownSource::Placed &p : source.pageContents(item.page)) {
            if (!p.footnote)
                QVERIFY(p.top + p.height <= note.top);
        }
        // Printed there.
        const bool sideways = fit == TableFit::Sideways;
        const QImage page = renderPage(letter(), DocumentInfo(), source, item.page, sideways ? 792 : 612);
        const qreal left = sideways ? source.sidewaysMargins(item.page)->left() : 72;
        QVERIFY(hasInk(page, QRectF(left + note.left, 72 + note.top, 200, note.height).toRect()));
        saveScreenshot(source, item.page, fit == TableFit::Sideways ? QStringLiteral("table-note-sideways")
                                                                    : QStringLiteral("table-note-split"));
    }
}

void TestPrintFigures::footnoteCarriesOver()
{
    const QString text = paragraphs(8, 70) + QStringLiteral("Here.[^long]\n\n") + paragraphs(8, 70, 20)
                         + QStringLiteral("[^long]: ") + paragraph(99, 1200) + u'\n';
    MarkdownSource::Options o = options();
    o.footnotesAtPageBottom = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    const int here = pageOfLine(source, lineOf(text, QStringLiteral("Here.")));
    QList<MarkdownSource::Placed> first, next;
    for (const MarkdownSource::Placed &p : source.pageContents(here)) {
        if (p.footnote)
            first.append(p);
    }
    for (const MarkdownSource::Placed &p : source.pageContents(here + 1)) {
        if (p.footnote)
            next.append(p);
    }
    QCOMPARE(first.size(), 1);
    QCOMPARE(next.size(), 1);
    QVERIFY(!first.first().whole);
    QVERIFY(!next.first().whole);
    const QString once = notesOnce(source, 1);
    QVERIFY2(once.isEmpty(), qPrintable(once));
    saveScreenshot(source, here, QStringLiteral("footnote-carried"));
    saveScreenshot(source, here + 1, QStringLiteral("footnote-carried"));
}

// A table on pages of its own whose header row is taller than a page, a
// footnote referred to further down, footnotes at the foot of the page: the
// layout ends (it went on for ever, the part under the repeated header 0
// high to leave room for the note), the note printed.
void TestPrintFigures::tallHeaderTableWithNoteOnOwnPagesEnds()
{
    const QString text = tallHeaderTable(80, 60, 40) + QStringLiteral("\n[^a]: The note.\n");
    for (const TableFit fit : {TableFit::Sideways, TableFit::Split}) {
        MarkdownSource::Options o = options();
        o.footnotesAtPageBottom = true;
        MarkdownSource source(text, o);
        source.paginate(content);
        ItemChoices c = choice(source, 0);
        c.fit = fit;
        {
            const Watchdog watchdog(10, "The layout of a table with a header taller than a page");
            relayout(source, o, {c});
        }
        QVERIFY(source.isComplete());
        QVERIFY(source.items()[0].page >= 0);
        int notes = 0;
        for (int page = 0; page < source.pageCount(); ++page) {
            for (const MarkdownSource::Placed &p : source.pageContents(page))
                notes += p.footnote;
        }
        QCOMPARE(notes, 1);
        const QString once = notesOnce(source, 1);
        QVERIFY2(once.isEmpty(), qPrintable(once));
    }
}

// A table whose header row is taller than half a page: the header once, the
// body under it on as many pages as it needs (it was repeated on each page
// with a unit of the body under it: a 1.4 KB file made 2,864 pages).
void TestPrintFigures::tallTableHeaderPrintedOnce()
{
    const QString text = tallHeaderTable(80, 60) + QStringLiteral("\nAfter the table.\n");
    const int after = lineOf(text, QStringLiteral("After the table."));
    MarkdownSource::Options o = options();
    MarkdownSource source(text, o);
    source.paginate(content);
    QVERIFY2(source.pageCount() <= 6, qPrintable(QString::number(source.pageCount())));
    QVERIFY(pageOfLine(source, after) >= 0);
    qreal shown = 0;
    for (int page = 0; page < source.pageCount(); ++page) {
        for (const MarkdownSource::Placed &p : placedOf(source, page, md::RowKind::Table)) {
            QVERIFY(!p.repeatHeader);
            shown += p.height;
        }
    }
    // On pages of their own too (sideways, or columns split over pages).
    for (const TableFit fit : {TableFit::Sideways, TableFit::Split}) {
        ItemChoices c = choice(source, 0);
        c.fit = fit;
        MarkdownSource own(text, o);
        own.paginate(content);
        relayout(own, o, {c});
        const int pages = own.pageCount() - 1; // (The page with the text after it.)
        QVERIFY2(pages <= (fit == TableFit::Split ? 2 : 1) * 8, qPrintable(QString::number(pages)));
        for (int page = 0; page < own.pageCount(); ++page) {
            for (const MarkdownSource::Placed &p : own.pageContents(page))
                QVERIFY(!p.repeatHeader);
        }
    }
    // A header of a few lines is still repeated.
    MarkdownSource shortHeader(tallHeaderTable(3, 120), o);
    shortHeader.paginate(content);
    QVERIFY(shortHeader.pageCount() > 1);
    QVERIFY(placedOf(shortHeader, 1, md::RowKind::Table).value(0).repeatHeader);
}

// Links' addresses as footnotes, numbered after the document's; the same
// address the same number.
void TestPrintFigures::linkAddressesAsFootnotes()
{
    const QString text = QStringLiteral("See [the notes](https://example.com/notes), [them again](https://example.com/notes) "
                                        "and [another](https://example.org/x).[^a]\n\n[^a]: A note.\n");
    MarkdownSource::Options o = options();
    o.linkFootnotes = true;
    MarkdownSource end(text, o);
    end.paginate(content);
    const QString printed = end.renderedTexts().join(u'\n');
    QVERIFY2(printed.contains(QStringLiteral("the notes2, them again2 and another3.1")), qPrintable(printed));
    QVERIFY(printed.contains(QStringLiteral("2 https://example.com/notes")));
    QVERIFY(printed.contains(QStringLiteral("3 https://example.org/x")));
    QCOMPARE(printed.count(QStringLiteral("https://example.com/notes")), 1);
    o.footnotesAtPageBottom = true;
    MarkdownSource bottom(text, o);
    bottom.paginate(content);
    int notes = 0;
    for (const MarkdownSource::Placed &p : bottom.pageContents(0))
        notes += p.footnote;
    QCOMPARE(notes, 3);
    saveScreenshot(bottom, 0, QStringLiteral("link-footnotes"));
}

// No paragraph leaves exactly one line at the foot or the top of a page.
void TestPrintFigures::singleLinesAtPageEdges()
{
    const auto singles = [](const MarkdownSource &source, qreal line) {
        int count = 0;
        for (int page = 0; page < source.pageCount(); ++page) {
            for (const MarkdownSource::Placed &p : source.pageContents(page)) {
                if (!p.whole && p.kind == md::RowKind::Normal && !p.beside && p.height < 1.5 * line)
                    ++count;
            }
        }
        return count;
    };
    MarkdownSource one(QStringLiteral("One line.\n"), options());
    one.paginate(content);
    const qreal line = one.pageContents(0).first().height;
    int on = 0;
    int off = 0;
    for (int words = 40; words < 400; words += 7) {
        const QString text = paragraphs(3, words) + paragraphs(6, 90, 10);
        MarkdownSource::Options o = options();
        MarkdownSource avoid(text, o);
        avoid.paginate(content);
        on += singles(avoid, line);
        o.avoidSingleLines = false;
        MarkdownSource any(text, o);
        any.paginate(content);
        off += singles(any, line);
    }
    QCOMPARE(on, 0);
    QVERIFY(off > 0);
}

// Each item's choices in a .vnprint file, by id, what is unknown kept.
void TestPrintFigures::itemChoicesRoundTrip()
{
    ItemChoices figure;
    figure.id = QStringLiteral("figure-1-1a2b3c4d");
    figure.number = false;
    figure.caption = QStringLiteral("Elevation profile");
    figure.width = FigureWidth::Percent;
    figure.widthPercent = 25;
    figure.where = FigurePlace::Bottom;
    figure.around = TextAround::WrapLeft;
    figure.align = ItemAlign::Right;
    figure.colours = DiagramColours::Visual;
    ItemChoices table;
    table.id = QStringLiteral("table-1-99887766");
    table.caption = QString(); // None, rather than from the document.
    table.fit = TableFit::Split;
    table.growIntoMargins = false;
    table.marginLimit = 15;
    table.smallestText = 6;
    table.columnWidths = ColumnWidths::Equal;
    table.repeatHeader = false;
    PrintSettings s;
    s.items = QJsonArray{QJsonObject{{QStringLiteral("id"), figure.id}, {QStringLiteral("fromLater"), 3}}};
    s.setItemChoices(figure);
    s.setItemChoices(table);
    QCOMPARE(s.items.size(), 2);
    QCOMPARE(s.items.at(0).toObject().value(QStringLiteral("fromLater")).toInt(), 3);
    QCOMPARE(s.itemChoices(), QList<ItemChoices>({figure, table}));
    const QString path = m_dir.filePath(QStringLiteral("notes.md.v0.vnprint"));
    QVERIFY(writeSettingsFile(path, s));
    const std::optional<PrintSettings> read = readSettingsFile(path);
    QVERIFY(read);
    QCOMPARE(read->itemChoices(), QList<ItemChoices>({figure, table}));
    QCOMPARE(read->items, s.items);
    // Only what is set is written; at the defaults again, the item goes
    // (unless it holds what this version does not know).
    QCOMPARE(ItemChoices{table.id}.toJson(), QJsonObject({{QStringLiteral("id"), table.id}}));
    s.setItemChoices(ItemChoices{table.id});
    QCOMPARE(s.items.size(), 1);
    s.setItemChoices(ItemChoices{figure.id});
    QCOMPARE(s.items.size(), 1);
    QCOMPARE(s.itemChoices().first(), ItemChoices{figure.id});
    // Values not understood keep their defaults.
    const ItemChoices odd = ItemChoices::fromJson(QJsonObject{{QStringLiteral("id"), QStringLiteral("x")},
                                                              {QStringLiteral("where"), QStringLiteral("sky")},
                                                              {QStringLiteral("widthPercent"), 900}});
    QCOMPARE(odd.where, FigurePlace::InText);
    QCOMPARE(odd.widthPercent, 100);
}

// The window: its choices reach the layout; an item's choices too, kept in
// the settings it saves.
void TestPrintFigures::windowPassesChoices()
{
    PrintDocument document;
    document.markdown = true;
    document.text = QStringLiteral("![Wide](wide.png)\n\n") + table(3, 2);
    document.figureScales.insert(figures::pictureId(QStringLiteral("wide.png")), {{1, 0.5}});
    PrintDialog dialog(document);
    auto *paper = dialog.findChild<QComboBox *>(QStringLiteral("paper"));
    paper->setCurrentIndex(paper->findData(int(QPageSize::Letter)));
    QTRY_VERIFY(dialog.source().isComplete());
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog.source());
    QVERIFY(markdown);
    QCOMPARE(markdown->options().paper, letter().paperSize());
    QCOMPARE(markdown->options().margins, letter().margin());
    QVERIFY(markdown->options().wrapNarrow); // (On by default.)
    QCOMPARE(markdown->options().figureScales, document.figureScales);
    QCOMPARE(dialog.items().size(), 2);
    ItemChoices c = dialog.itemChoices(dialog.items()[1].id);
    QCOMPARE(c.id, dialog.items()[1].id);
    c.caption = QStringLiteral("Results");
    c.number = true;
    dialog.setItemChoices(c);
    QTRY_VERIFY(dialog.source().isComplete());
    QCOMPARE(dialog.items()[1].number, 1);
    QCOMPARE(dialog.items()[1].caption, QStringLiteral("Results"));
    QCOMPARE(dialog.settings().itemChoices(), QList<ItemChoices>({c}));
    QCOMPARE(dialog.itemChoices(c.id), c);
}

// The 2,000-block document with all of it on: the first page as quickly as
// before.
void TestPrintFigures::largeDocumentStaysFast()
{
    QString text;
    for (int i = 0; i < 400; ++i) {
        text += QStringLiteral("## Part %1\n\n").arg(i);
        text += paragraph(i, 40) + QStringLiteral(" with $x_%1^2 + y$ inline.[^n%1]\n\n").arg(i);
        text += QStringLiteral("- one %1\n- two\n- three\n\n").arg(i);
        if (i % 2)
            text += QStringLiteral("```cpp\nint f%1(int x) {\n    return x * %1;\n}\n```\n\n").arg(i);
        else
            text += table(3, 4) + u'\n';
        text += i % 5 == 0 ? QStringLiteral("$$\n\\sum_{k=1}^{%1} k = \\frac{n(n+1)}{2}\n$$\n\n").arg(i)
                           : paragraph(i + 1000, 25) + QStringLiteral("\n\n");
        text += QStringLiteral("[^n%1]: Note %1.\n\n").arg(i);
    }
    MarkdownSource::Options o = options();
    o.numberFigures = true;
    o.mentionMoved = true;
    o.wrapNarrow = true;
    o.footnotesAtPageBottom = true;
    // This thread's processor time: the layout's own work, which a busy
    // machine does not stretch. (Formulas are drawn by the math worker,
    // another process, and waited for: not counted.)
    ThreadCpuTimer timer;
    MarkdownSource source(text, o);
    source.beginPaginate(content);
    source.paginateMore(40);
    const qint64 first = timer.restart();
    QVERIFY(source.pageCount() >= 1);
    source.paginateMore(-1);
    const qint64 all = timer.elapsed();
    qInfo("2,000 blocks, %d pages: first pages %lld ms, all %lld ms", source.pageCount(), first, all);
    QVERIFY2(first < 1000, qPrintable(QString::number(first)));
    QVERIFY(source.items().size() == 200);
    QCOMPARE(source.items().constLast().number, 200);
}

// A report of many distinct photos: the pages keep at most so many bytes of
// decoded pictures (each was kept for good, some GiB for hundreds of
// photos), reading them again for a page painted later; the pages look the
// same.
void TestPrintFigures::picturesHeldAreBounded()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const int count = 16;
    QString text;
    for (int i = 0; i < count; ++i) {
        makePicture(dir.path(), QStringLiteral("photo%1.png").arg(i), 1200 + i, 900);
        text += QStringLiteral("![Photo %1](photo%1.png)\n\n").arg(i) + paragraph(i, 30) + QStringLiteral("\n\n");
    }
    // (Each is some 17 MiB as printed: 384 pixels an inch across the column.)
    const int limitKiB = 40 * 1024;
    MarkdownSource::setPictureLimitKiB(limitKiB);
    const auto reset = qScopeGuard([] { MarkdownSource::setPictureLimitKiB(-1); });
    MarkdownSource::Options o = options();
    o.baseDirectory = dir.path();
    MarkdownSource source(text, o);
    source.paginate(content);
    QVERIFY(source.pageCount() >= count / 2);
    DocumentInfo info;
    const QImage first = renderPage(letter(), info, source, 0, 600);
    QVERIFY(hasInk(first, first.rect()));
    for (int page = 0; page < source.pageCount(); ++page)
        renderPage(letter(), info, source, page, 600);
    qInfo("pictures held: %lld KiB of %d photos", qlonglong(source.pictureBytes() / 1024), count);
    QVERIFY2(source.pictureBytes() <= qsizetype(limitKiB) * 1024,
             qPrintable(QString::number(source.pictureBytes() / 1024)));
    QVERIFY(source.pictureBytes() > 0); // The last pages' are kept.
    // Read again: the same page.
    QCOMPARE(renderPage(letter(), info, source, 0, 600), first);
    // And as laid out with no limit.
    MarkdownSource::setPictureLimitKiB(-1);
    MarkdownSource whole(text, o);
    whole.paginate(content);
    QCOMPARE(whole.pageCount(), source.pageCount());
    for (int page = 0; page < source.pageCount(); ++page)
        QCOMPARE(renderPage(letter(), info, source, page, 600), renderPage(letter(), info, whole, page, 600));
}

// A long document: the pages keep at most so many rendered blocks (each was
// kept for good, some 42 KiB each: 1.7 GiB for 40,000 blocks), making those
// let go again when painted; the pages, their items, the page of a place
// and the text are the same.
void TestPrintFigures::blocksKeptAreBounded()
{
    QString text;
    for (int i = 0; i < 100; ++i) {
        text += QStringLiteral("## Part %1\n\n").arg(i);
        text += paragraph(i, 50) + QStringLiteral(" with $x_%1^2$ and [a link](https://example.org/%1).[^n%1]\n\n").arg(i);
        text += QStringLiteral("- [ ] one %1\n- [x] two\n\n").arg(i);
        if (i % 4 == 0)
            text += table(3, 3) + u'\n';
        else if (i % 4 == 1)
            text += QStringLiteral("```cpp\nint f%1(int x) {\n    return x * %1;\n}\n```\n\n").arg(i);
        else if (i % 4 == 2)
            text += QStringLiteral("$$\n\\sum_{k=1}^{%1} k = \\frac{n(n+1)}{2}\n$$\n\n").arg(i);
        else
            text += table(12, 6, QStringLiteral("a rather long value")) + u'\n';
        text += QStringLiteral("[^n%1]: Note %1, [see](https://example.com/%1).\n\n").arg(i);
    }
    MarkdownSource::Options o = options();
    o.numberFigures = true;
    o.numberEquations = true;
    o.footnotesAtPageBottom = true;
    o.linkAddresses = true;
    const int limit = 30;
    MarkdownSource::setBlockLimit(limit);
    const auto reset = qScopeGuard([] { MarkdownSource::setBlockLimit(-1); });
    // Warm the math cache so eviction counts are measured on finished blocks
    // (pending math blocks are pinned in memory until their formulas arrive).
    {
        MarkdownSource warm(text, o);
        warm.paginate(content);
        while (warm.mathDrawing() > 0) {
            math::waitForSettled();
            warm.picturesArrived();
            warm.paginate(content);
        }
    }
    MarkdownSource source(text, o);
    source.paginate(content);
    // (A table's caption goes with it.)
    QVERIFY2(source.blocksKept() <= 2 * limit, qPrintable(QString::number(source.blocksKept())));
    MarkdownSource::setBlockLimit(1 << 30);
    MarkdownSource whole(text, o);
    whole.paginate(content);
    QVERIFY(whole.blocksKept() > 500);
    MarkdownSource::setBlockLimit(limit);
    QCOMPARE(source.pageCount(), whole.pageCount());
    QCOMPARE(source.renderCount(), whole.renderCount());
    DocumentInfo info;
    for (int page = 0; page < source.pageCount(); ++page) {
        const QImage a = renderPage(letter(), info, source, page, 500);
        const QImage b = renderPage(letter(), info, whole, page, 500);
        QVERIFY2(a == b, qPrintable(QString::number(page)));
        QCOMPARE(source.pageContents(page).size(), whole.pageContents(page).size());
    }
    QVERIFY(source.remadeCount() > 0);
    QVERIFY2(source.blocksKept() <= 2 * limit, qPrintable(QString::number(source.blocksKept())));
    for (int i = 0; i < source.items().size(); ++i) {
        QCOMPARE(source.items()[i].page, whole.items()[i].page);
        QCOMPARE(source.items()[i].rect, whole.items()[i].rect);
    }
    for (qsizetype at = 0; at < text.size(); at += 997)
        QCOMPARE(source.pageAt(int(at)), whole.pageAt(int(at)));
    QCOMPARE(source.renderedTexts(), whole.renderedTexts());
    // (Tables on pages of their own too.)
    QVERIFY(std::any_of(source.items().begin(), source.items().end(), [](const MarkdownSource::Item &i) { return i.moved; }));
}

// A linked picture, links' addresses as footnotes at the foot of the page:
// its note is on the page it is on, wherever it is placed (it had none at
// the bottom of a page, or at the top of the next).
void TestPrintFigures::figureKeepsLinkNotesWherePlaced()
{
    const QString text = paragraphs(2, 60) + QStringLiteral("[![Wide](wide.png)](https://example.com/wide)\n\n"
                                                            "Right after the picture.\n\n")
                         + paragraphs(8, 60, 10);
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    o.linkFootnotes = true;
    o.footnotesAtPageBottom = true;
    const auto notePages = [](const MarkdownSource &source) {
        QList<int> pages;
        for (int page = 0; page < source.pageCount(); ++page) {
            for (const MarkdownSource::Placed &p : source.pageContents(page)) {
                if (p.footnote)
                    pages.append(page);
            }
        }
        return pages;
    };
    for (const FigurePlace where : {FigurePlace::InText, FigurePlace::Bottom, FigurePlace::Top}) {
        MarkdownSource source(text, o);
        source.paginate(content);
        QCOMPARE(source.items().size(), 1);
        ItemChoices c = choice(source, 0);
        c.where = where;
        relayout(source, o, {c});
        const int page = source.items()[0].page;
        QVERIFY(page >= 0);
        QCOMPARE(notePages(source), QList<int>{page});
        const QString once = notesOnce(source, 1);
        QVERIFY2(once.isEmpty(), qPrintable(once));
    }
    // Too tall for the room left at the bottom of the first page: at the
    // bottom of the next, its note there too.
    const QString later = paragraphs(9, 60) + QStringLiteral("[![Wide](wide.png)](https://example.com/wide)\n\n")
                          + paragraphs(8, 60, 10);
    MarkdownSource source(later, o);
    source.paginate(content);
    ItemChoices c = choice(source, 0);
    c.where = FigurePlace::Bottom;
    relayout(source, o, {c});
    QCOMPARE(source.items()[0].page, 1);
    QCOMPARE(notePages(source), QList<int>{1});
    // A numbered picture that moves on to the next page: its note goes with it.
    o.numberFigures = true;
    bool moved = false;
    for (int before = 4; before < 14 && !moved; ++before) {
        MarkdownSource numbered(paragraphs(before, 60) + QStringLiteral("[![Wide](wide.png)](https://example.com/wide)\n\n")
                                    + paragraphs(8, 60, 10),
                                o);
        numbered.paginate(content);
        if (!numbered.items()[0].moved)
            continue;
        moved = true;
        QVERIFY(numbered.items()[0].page > 0);
        QCOMPARE(notePages(numbered), QList<int>{numbered.items()[0].page});
    }
    QVERIFY(moved);
}

// A table on a sideways page of its own whose footnote is longer than the
// room under it: the rest of the note on the pages after it (it ran off the
// page, cut off).
void TestPrintFigures::longNoteOnSidewaysTableCarriesOver()
{
    const QString text = table(9, 10, QStringLiteral("a long value"), QStringLiteral("Run[^t]"))
                         + QStringLiteral("\nAfter.\n\n[^t]: ") + paragraph(7, 1500) + u'\n';
    MarkdownSource::Options o = options();
    o.footnotesAtPageBottom = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    ItemChoices c = choice(source, 0);
    c.fit = TableFit::Sideways;
    relayout(source, o, {c});
    const int first = source.items()[0].page;
    QVERIFY(source.isSideways(first));
    QList<std::pair<int, MarkdownSource::Placed>> parts;
    for (int page = 0; page < source.pageCount(); ++page) {
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (p.footnote)
                parts.append({page, p});
        }
    }
    QVERIFY2(parts.size() >= 2, qPrintable(QString::number(parts.size())));
    const QString once = notesOnce(source, 1);
    QVERIFY2(once.isEmpty(), qPrintable(once));
    QCOMPARE(parts.first().first, first);
    QVERIFY(!parts.first().second.whole);
    qreal shown = 0;
    for (const auto &[page, p] : parts) {
        const qreal foot = source.isSideways(page) ? source.sidewaysSize().height() : content.height();
        QVERIFY2(p.top + p.height <= foot + 0.5, qPrintable(QStringLiteral("page %1: %2 + %3 > %4").arg(page).arg(p.top).arg(p.height).arg(foot)));
        shown += p.height;
    }
    // All of it, in order on the pages after the table's.
    QVERIFY(shown > source.sidewaysSize().height());
    for (qsizetype i = 1; i < parts.size(); ++i)
        QCOMPARE(parts[i].first, parts[i - 1].first + 1);
    // Printed there: ink near the foot of the last.
    const int last = parts.last().first;
    saveScreenshot(source, first, QStringLiteral("long-note-sideways"));
    saveScreenshot(source, last, QStringLiteral("long-note-sideways"));
    const QImage page = renderPage(letter(), DocumentInfo(), source, last, source.isSideways(last) ? 792 : 612);
    QVERIFY(hasInk(page, page.rect()));
    // "After." follows them.
    QVERIFY(pageOfLine(source, lineOf(text, QStringLiteral("After."))) >= 0);
}

// A sideways page shorter than the rule over its footnotes (A10 paper, say):
// the notes still end, a part on each page (it went on making empty pages
// once a note was placed, as no room was ever left under the rule).
void TestPrintFigures::noteOnTinySidewaysPageEnds()
{
    const QString text = table(4, 3, QStringLiteral("value"), QStringLiteral("Run[^t]"))
                         + QStringLiteral("\nAfter.\n\n[^t]: A short note.\n");
    // A10 paper (74 x 105 pt) with wide margins top and bottom: sideways, 10
    // down.
    MarkdownSource::Options o = options();
    o.paper = QSizeF(74, 105);
    o.margins = QMarginsF(8, 32, 8, 32);
    const QSizeF tiny(58, 41);
    o.footnotesAtPageBottom = true;
    const Watchdog watchdog(10, "The layout of a footnote on a tiny sideways page");
    MarkdownSource source(text, o);
    source.paginate(tiny);
    ItemChoices c = choice(source, 0);
    c.fit = TableFit::Sideways;
    o.items = {c};
    source.setOptions(o);
    source.paginate(tiny);
    QVERIFY(source.isComplete());
    QVERIFY(source.isSideways(source.items()[0].page));
    QVERIFY2(source.pageCount() < 200, qPrintable(QString::number(source.pageCount())));
    QVERIFY(pageOfLine(source, lineOf(text, QStringLiteral("After."))) >= 0);
    // All of the note, each part of it on its page (it was all under the
    // rule, below the page's foot, so none of it printed).
    const QString wrong = notesOnce(source, 1);
    QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
    for (int page = 0; page < source.pageCount(); ++page) {
        const qreal foot = source.isSideways(page) ? source.sidewaysSize().height() : tiny.height();
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (p.footnote)
                QVERIFY2(p.top >= 0 && p.top + p.height <= foot + 1e-6,
                         qPrintable(QStringLiteral("page %1: %2 + %3 > %4").arg(page).arg(p.top).arg(p.height).arg(foot)));
        }
    }
}

// A sideways page with no room for the rule over its footnotes (A10 paper
// with margins that leave it a point of height): no rule is drawn (it was,
// over the notes, in the room it did not have); on a page with room, it is.
void TestPrintFigures::noRuleWhereNoRoomForIt()
{
    const QString text = table(4, 2, QStringLiteral("value"), QStringLiteral("Run[^t]"))
                         + QStringLiteral("\nAfter.\n\n[^t]: A short note.\n");
    MarkdownSource::Options o = options();
    o.paper = QSizeF(74, 105);
    o.margins = QMarginsF(8, 36.5, 8, 36.5);
    o.footnotesAtPageBottom = true;
    const QSizeF tiny(58, 32);
    const Watchdog watchdog(20, "The layout of a footnote on a tiny sideways page");
    MarkdownSource source(text, o);
    source.paginate(tiny);
    ItemChoices c = choice(source, 0);
    c.fit = TableFit::Sideways;
    o.items = {c};
    source.setOptions(o);
    source.paginate(tiny);
    QVERIFY(source.isComplete());
    QVERIFY(source.sidewaysSize().height() < 2);
    PageSetup setup;
    setup.paper = QPageSize(QSizeF(74, 105), QPageSize::Point, QString(), QPageSize::ExactMatch);
    setup.header = Header::None;
    setup.footer = Footer::None;
    int checked = 0;
    for (int page = 0; page < source.pageCount(); ++page) {
        const QList<MarkdownSource::Placed> placed = source.pageContents(page);
        if (!source.isSideways(page)
            || std::none_of(placed.begin(), placed.end(), [](const MarkdownSource::Placed &p) { return p.footnote; }))
            continue;
        ++checked;
        const int run = longestRuleRun(renderPage(setup, DocumentInfo(), source, page, 420));
        // (The rule there is a third of the width, 76 pixels; the text
        // and the table's lines make runs up to 11.)
        QVERIFY2(run < 40, qPrintable(QStringLiteral("page %1: a rule %2 pixels long").arg(page).arg(run)));
    }
    QVERIFY(checked > 0);
    // A letter page with room: its notes under a rule.
    MarkdownSource::Options roomyOptions = options();
    roomyOptions.footnotesAtPageBottom = true;
    MarkdownSource roomy(QStringLiteral("Start[^t].\n\n[^t]: A short note.\n"), roomyOptions);
    roomy.paginate(content);
    QVERIFY(roomy.isComplete());
    QVERIFY(longestRuleRun(renderPage(letter(), DocumentInfo(), roomy, 0, 612)) >= 40);
    // And a sideways page of letter paper.
    roomyOptions.items.clear();
    MarkdownSource wide(text, roomyOptions);
    wide.paginate(content);
    ItemChoices sideways = choice(wide, 0);
    sideways.fit = TableFit::Sideways;
    roomyOptions.items = {sideways};
    wide.setOptions(roomyOptions);
    wide.paginate(content);
    QVERIFY(wide.isComplete());
    const int widePage = wide.items()[0].page;
    QVERIFY(wide.isSideways(widePage));
    const QList<MarkdownSource::Placed> widePlaced = wide.pageContents(widePage);
    QVERIFY(std::any_of(widePlaced.begin(), widePlaced.end(), [](const MarkdownSource::Placed &p) { return p.footnote; }));
    QVERIFY(longestRuleRun(renderPage(letter(), DocumentInfo(), wide, widePage, 792)) >= 40);
}

// The layout ends within a budget of pages, whatever it does (a backstop
// for a layout that would go on making pages): stopped there, it is
// complete. A document with far more pages than rows is within it.
void TestPrintFigures::layoutHasPageBudget()
{
    QString text = QStringLiteral("# Log\n\n```text\n");
    for (int i = 0; i < 12000; ++i)
        text += QStringLiteral("line %1 of the log\n").arg(i);
    text += QStringLiteral("```\n\nThe end.\n");
    MarkdownSource source(text, options());
    source.paginate(content);
    QVERIFY(source.isComplete());
    QVERIFY2(source.pageCount() > 100, qPrintable(QString::number(source.pageCount())));
    QCOMPARE(pageOfLine(source, lineOf(text, QStringLiteral("The end."))), source.pageCount() - 1);
    MarkdownSource::setPageBudget(5);
    const auto reset = qScopeGuard([] { MarkdownSource::setPageBudget(-1); });
    MarkdownSource stopped(text, options());
    stopped.beginPaginate(content);
    QVERIFY(stopped.paginateMore(-1));
    QVERIFY(stopped.isComplete());
    QCOMPARE(stopped.pageCount(), 5);
    QVERIFY(stopped.isCutShort());
    QVERIFY(!source.isCutShort());
}

// A long footnote on pages so short that the rule over it takes half the
// room: it goes on a little on each page, to its end (the page budget
// stopped it a fifth of the way, as if the layout were complete).
void TestPrintFigures::longNoteOnShortPagesEnds()
{
    const QString text = QStringLiteral("Start[^t].\n\nAfter.\n\n[^t]: ")
                         + QStringLiteral("This is a long ordinary footnote. ").repeated(40) + u'\n';
    MarkdownSource::Options o = options();
    o.footnotesAtPageBottom = true;
    MarkdownSource source(text, o);
    source.paginate(QSizeF(150, 24));
    QVERIFY(source.isComplete());
    QVERIFY(!source.isCutShort());
    const QString wrong = notesOnce(source, 1);
    QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
    QVERIFY(pageOfLine(source, lineOf(text, QStringLiteral("After."))) >= 0);
}

// A linked picture placed at the bottom, after a long footnote that goes on
// over the pages after it, and before another note: each note is printed
// once (the picture's was printed with it and again after the long one).
void TestPrintFigures::movedFigureNoteAfterCarriedNoteOnce()
{
    makePicture(m_dir.path(), QStringLiteral("small.png"), 20, 20);
    const QString text = QStringLiteral("Start[^long].\n\n[![Photo](small.png)](https://example.com/p)\n\nAfter[^short].\n\n[^long]: ")
                         + QStringLiteral("This is a long ordinary footnote. ").repeated(30)
                         + QStringLiteral("\n\n[^short]: A short note.\n");
    MarkdownSource::Options o = options();
    o.footnotesAtPageBottom = true;
    o.linkFootnotes = true;
    o.captions = false;
    o.baseDirectory = m_dir.path();
    for (const int height : {95, 120, 150, 175, 200}) {
        const QSizeF size(180, height);
        o.items.clear();
        MarkdownSource source(text, o);
        source.paginate(size);
        QCOMPARE(source.items().size(), 1);
        ItemChoices c = choice(source, 0);
        c.where = FigurePlace::Bottom;
        o.items = {c};
        source.setOptions(o);
        source.paginate(size);
        QVERIFY(source.isComplete());
        QVERIFY(source.items()[0].page >= 0);
        const QString wrong = notesOnce(source, 3);
        QVERIFY2(wrong.isEmpty(), qPrintable(QStringLiteral("%1 high: %2").arg(height).arg(wrong)));
    }
}

// A linked picture placed at the bottom after a long footnote that goes on
// over the pages after it: its link note is printed once, on the picture's
// page (the notes waiting after the long one took it in and printed it on a
// page before the picture, which then left it out).
void TestPrintFigures::movedFigureNoteOnItsPage()
{
    const Watchdog watchdog(120, "Moved pictures' notes over many page heights");
    QStringList failures;
    int cases = 0;
    MarkdownSource::Options o = options();
    o.footnotesAtPageBottom = true;
    o.linkFootnotes = true;
    o.captions = false;
    o.baseDirectory = m_dir.path();
    for (const int pictureHeight : {20, 40, 55, 70, 85, 100, 120}) {
        const QString name = QStringLiteral("moved%1.png").arg(pictureHeight);
        makePicture(m_dir.path(), name, 20, pictureHeight);
        for (const int repeat : {8, 30}) {
            const QString text = QStringLiteral("Start[^long].\n\n[![Photo](%1)](https://example.com/p)\n\nAfter[^short].\n\n[^long]: ").arg(name)
                                 + QStringLiteral("This is a long ordinary footnote. ").repeated(repeat)
                                 + QStringLiteral("\n\n[^short]: A short note.\n");
            for (int height = 100; height <= 200; height += 5) {
                ++cases;
                const QString where = QStringLiteral("picture %1 px, note x%2, %3 pt high: ").arg(pictureHeight).arg(repeat).arg(height);
                const QSizeF size(180, height);
                o.items.clear();
                MarkdownSource source(text, o);
                source.paginate(size);
                QCOMPARE(source.items().size(), 1);
                ItemChoices c = choice(source, 0);
                c.where = FigurePlace::Bottom;
                o.items = {c};
                source.setOptions(o);
                source.paginate(size);
                QVERIFY2(source.isComplete(), qPrintable(where));
                const int figurePage = source.items()[0].page;
                QVERIFY2(figurePage >= 0, qPrintable(where));
                // (A moved picture's note comes after those of the text
                // that follows it: not in note order.)
                if (const QString wrong = notesOnce(source, 3, false); !wrong.isEmpty())
                    failures.append(where + wrong);
                QList<int> linkPages;
                for (int page = 0; page < source.pageCount(); ++page) {
                    for (const MarkdownSource::Placed &p : source.pageContents(page)) {
                        if (p.footnote && p.firstLine == -1)
                            linkPages.append(page);
                    }
                }
                if (linkPages != QList<int>{figurePage}) {
                    QStringList l;
                    for (const int n : std::as_const(linkPages))
                        l.append(QString::number(n));
                    failures.append(where + QStringLiteral("picture on page %1, its note on %2").arg(figurePage).arg(l.join(u',')));
                }
            }
        }
    }
    QVERIFY2(failures.isEmpty(), qPrintable(QStringLiteral("%1 of %2 wrong:\n").arg(failures.size()).arg(cases) + failures.join(u'\n')));
}

// The check above on listings made up for it: two whole notes printed in
// reverse order are caught (each was checked alone, so they passed), unless
// the document does not need them in order; a part that does not go on
// where the one before ended, or a note cut short, is caught too.
void TestPrintFigures::notesOnceChecksOrder()
{
    const auto part = [](int note, qreal from, qreal height, bool ends) {
        MarkdownSource::Placed p;
        p.footnote = true;
        p.note = note;
        p.noteFrom = from;
        p.height = height;
        p.noteEnds = ends;
        return p;
    };
    const QList<QList<MarkdownSource::Placed>> inOrder{{part(0, 0, 10, true)}, {part(1, 0, 8, true)}};
    QCOMPARE(notesOnceIn(inOrder, 2), QString());
    const QList<QList<MarkdownSource::Placed>> reversed{{part(1, 0, 8, true)}, {part(0, 0, 10, true)}};
    QVERIFY(!notesOnceIn(reversed, 2).isEmpty());
    QCOMPARE(notesOnceIn(reversed, 2, false), QString());
    const QList<QList<MarkdownSource::Placed>> samePage{{part(1, 0, 8, true), part(0, 0, 10, true)}};
    QVERIFY(!notesOnceIn(samePage, 2).isEmpty());
    // A note going on over pages, the next after it: in order.
    const QList<QList<MarkdownSource::Placed>> carried{{part(0, 0, 6, false)}, {part(0, 6, 4, true), part(1, 0, 8, true)}};
    QCOMPARE(notesOnceIn(carried, 2), QString());
    const QList<QList<MarkdownSource::Placed>> gap{{part(0, 0, 6, false)}, {part(0, 7, 3, true), part(1, 0, 8, true)}};
    QVERIFY(!notesOnceIn(gap, 2).isEmpty());
    const QList<QList<MarkdownSource::Placed>> cutShort{{part(0, 0, 6, false)}, {part(1, 0, 8, true)}};
    QVERIFY(!notesOnceIn(cutShort, 2, false).isEmpty());
}

// Pictures in footnotes at the foot of the page, and in text beside a
// figure: within the bytes of decoded pictures the pages keep (they were
// kept for good, uncounted), read again when painted; the pages the same.
void TestPrintFigures::notePicturesHeldAreBounded()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const int count = 24;
    makePicture(dir.path(), QStringLiteral("narrow.png"), 240, 600);
    QString text;
    QString notes;
    for (int i = 0; i < count; ++i) {
        makePicture(dir.path(), QStringLiteral("note%1.png").arg(i), 800 + i, 600);
        makePicture(dir.path(), QStringLiteral("beside%1.png").arg(i), 400 + i, 300);
        text += QStringLiteral("Claim %1.[^n%1]\n\n").arg(i) + paragraph(i, 40) + QStringLiteral("\n\n");
        text += QStringLiteral("![Narrow %1](narrow.png)\n\nBeside ![b](beside%1.png) it.\n\n").arg(i);
        notes += QStringLiteral("[^n%1]: ![Note photo %1](note%1.png)\n\n").arg(i);
    }
    text += notes;
    // (Each is drawn the column's width: some 12 MiB decoded, 590 MiB in all.)
    const int limitKiB = 32 * 1024;
    MarkdownSource::setPictureLimitKiB(limitKiB);
    const auto reset = qScopeGuard([] { MarkdownSource::setPictureLimitKiB(-1); });
    MarkdownSource::Options o = options();
    o.baseDirectory = dir.path();
    o.footnotesAtPageBottom = true;
    o.wrapNarrow = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    DocumentInfo info;
    for (int page = 0; page < source.pageCount(); ++page)
        renderPage(letter(), info, source, page, 300);
    qInfo("pictures held: %lld KiB (limit %d KiB)", qlonglong(source.pictureBytes() / 1024), limitKiB);
    QVERIFY2(source.pictureBytes() <= qsizetype(limitKiB) * 1024, qPrintable(QString::number(source.pictureBytes() / 1024)));
    QVERIFY(source.pictureBytes() > 0);
    MarkdownSource::setPictureLimitKiB(-1);
    MarkdownSource whole(text, o);
    whole.paginate(content);
    QVERIFY(whole.pictureBytes() > qsizetype(limitKiB) * 1024); // (The test has pictures enough.)
    QCOMPARE(whole.pageCount(), source.pageCount());
    MarkdownSource::setPictureLimitKiB(limitKiB);
    for (int page = 0; page < source.pageCount(); ++page)
        QCOMPARE(renderPage(letter(), info, source, page, 300), renderPage(letter(), info, whole, page, 300));
    QVERIFY(source.pictureBytes() <= qsizetype(limitKiB) * 1024);
}

// Figures, their captions, text beside them, notes and tables with
// pictures: rendered blocks kept within the limit like the others (they
// were kept for good), made again when painted; the pages the same.
// Diagrams too, drawn again if the diagrams' cache has lost them: on a
// worker, never on this thread, the page waiting for them (pageWaits).
void TestPrintFigures::figureBlocksKeptAreBounded()
{
    QString text;
    QString notes;
    for (int i = 0; i < 60; ++i) {
        text += QStringLiteral("![Photo %1](small.png)\n\n").arg(i);
        text += QStringLiteral("![Narrow %1](profile.png)\n\nBeside it %1.\n\n").arg(i);
        text += QStringLiteral("| ![p](small.png) | cell %1 |\n|---|---|\n| a | b |\n\n").arg(i);
        text += QStringLiteral("Said %1.[^n%1]\n\n").arg(i);
        notes += QStringLiteral("[^n%1]: ![n](small.png) note %1\n\n").arg(i);
        if (i % 20 == 0)
            text += QStringLiteral("```mermaid\nflowchart LR\n  A%1 --> B%1\n```\n\n").arg(i);
    }
    text += notes;
    MarkdownSource::Options o = options();
    o.baseDirectory = m_dir.path();
    o.numberFigures = true;
    o.wrapNarrow = true;
    o.footnotesAtPageBottom = true;
    const auto settle = [&](MarkdownSource &source) {
        source.paginate(content);
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     source.picturesArrived();
                                     source.paginate(content);
                                     return !source.isPending();
                                 }()),
                                 20000);
    };
    const int limit = 30;
    MarkdownSource::setBlockLimit(limit);
    const auto reset = qScopeGuard([] {
        MarkdownSource::setBlockLimit(-1);
        DiagramNotifier::setCacheLimitKiB(64 * 1024);
    });
    MarkdownSource source(text, o);
    settle(source);
    qInfo("blocks kept: %d (limit %d)", source.blocksKept(), limit);
    QVERIFY2(source.blocksKept() <= 2 * limit, qPrintable(QString::number(source.blocksKept())));
    MarkdownSource::setBlockLimit(1 << 30);
    MarkdownSource whole(text, o);
    settle(whole);
    QVERIFY(whole.blocksKept() > 300);
    MarkdownSource::setBlockLimit(limit);
    // The diagrams' cache emptied: drawn again when made again, on a worker
    // (held here: making the pages' blocks draws nothing on this thread).
    DiagramNotifier::setCacheLimitKiB(0);
    DiagramNotifier::setCacheLimitKiB(64 * 1024);
    const int drawn = DiagramNotifier::renderCount();
    QCOMPARE(source.pageCount(), whole.pageCount());
    int waiting = 0;
    {
        HeldPool held;
        for (int page = 0; page < source.pageCount(); ++page)
            waiting += source.pageWaits(page);
        QCOMPARE(DiagramNotifier::renderCount(), drawn);
    }
    QVERIFY(waiting > 0);
    DocumentInfo info;
    for (int page = 0; page < source.pageCount(); ++page) {
        QTRY_VERIFY_WITH_TIMEOUT(!source.pageWaits(page), 30000);
        const QImage a = renderPage(letter(), info, source, page, 300);
        const QImage b = renderPage(letter(), info, whole, page, 300);
        QVERIFY2(a == b, qPrintable(QString::number(page)));
    }
    QVERIFY(source.remadeCount() > 0);
    QVERIFY(DiagramNotifier::renderCount() > drawn);
    QVERIFY2(source.blocksKept() <= 2 * limit, qPrintable(QString::number(source.blocksKept())));
    for (int i = 0; i < source.items().size(); ++i)
        QCOMPARE(source.items()[i].rect, whole.items()[i].rect);
}

// Diagrams' drawings count among the pictures a document's pages hold: let
// go with their blocks past the limit, whatever the diagrams' cache keeps
// (the drawings of many large diagrams were all kept, past the limit).
void TestPrintFigures::diagramDrawingsHeldAreBounded()
{
    QString text;
    for (int i = 0; i < 24; ++i)
        text += QStringLiteral("```mermaid\nflowchart LR\n  A%1[\"%2\"] --> B%1\n```\n\n").arg(i).arg(QString(750, u'W'));
    const auto emptyCache = [] {
        DiagramNotifier::setCacheLimitKiB(0);
        DiagramNotifier::setCacheLimitKiB(64 * 1024);
    };
    const int limitKiB = 4 * 1024;
    const auto reset = qScopeGuard([] { MarkdownSource::setPictureLimitKiB(-1); });
    emptyCache();
    const qsizetype before = DiagramDrawing::liveBytes();
    qsizetype all = 0;
    {
        MarkdownSource whole(text, options());
        whole.paginate(content);
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     whole.picturesArrived();
                                     whole.paginate(content);
                                     return !whole.isPending();
                                 }()),
                                 60000);
        all = DiagramDrawing::liveBytes() - before;
    }
    emptyCache();
    MarkdownSource::setPictureLimitKiB(limitKiB);
    MarkdownSource source(text, options());
    source.paginate(content);
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                 source.picturesArrived();
                                 source.paginate(content);
                                 return !source.isPending();
                             }()),
                             60000);
    emptyCache();
    const qsizetype held = DiagramDrawing::liveBytes() - before;
    qInfo("drawings of 24 diagrams: %lld KiB; held within %d KiB: %lld KiB", qlonglong(all / 1024), limitKiB,
          qlonglong(held / 1024));
    QVERIFY2(all > 3 * qsizetype(limitKiB) * 1024, qPrintable(QString::number(all)));
    QVERIFY2(held <= qsizetype(limitKiB) * 1024 + all / 24, qPrintable(QString::number(held)));
}

// A page found ready to paint stays ready (nothing changing meanwhile):
// what is let go to keep within the limit on pictures is other pages'
// blocks, not the blocks of the page just found ready, even ones made
// before the other pages'.
void TestPrintFigures::pageReadyStaysReady()
{
    QString text;
    for (int i = 0; i < 60; ++i)
        text += QStringLiteral("```mermaid\nflowchart LR\n  A%1[\"%2\"] --> B%1\n```\n\n").arg(i).arg(QString(750, u'W'));
    const auto emptyCache = [] {
        DiagramNotifier::setCacheLimitKiB(0);
        DiagramNotifier::setCacheLimitKiB(64 * 1024);
    };
    const auto reset = qScopeGuard([] { MarkdownSource::setPictureLimitKiB(-1); });
    MarkdownSource source(text, options());
    source.paginate(content);
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                 source.picturesArrived();
                                 source.paginate(content);
                                 return !source.isPending();
                             }()),
                             60000);
    QVERIFY(source.pageCount() >= 3);
    // Room for a page and a half of pictures (all of them held as laid out),
    // and none in the diagrams' cache.
    const qsizetype page = source.pictureBytes() / source.pageCount();
    QVERIFY(page > 0);
    MarkdownSource::setPictureLimitKiB(int(page * 3 / 2 / 1024));
    emptyCache();
    // Page 2 is ready as laid out; what goes is the oldest: page 0, and
    // the start of page 1.
    QVERIFY(!source.pageWaits(2));
    // Page 1's start drawn again: ready. Its end, made before page 2,
    // stays (page 2 goes), so page 1 is still ready, nothing drawn since.
    QTRY_VERIFY_WITH_TIMEOUT(!source.pageWaits(1), 30000);
    QVERIFY(!source.pageWaits(1));
}

// A diagram placed at the bottom of its page, and one in a footnote at the
// foot of the page, let go and their drawings gone from the diagrams'
// cache: the page waits for them, as for any other diagram on it, rather
// than painting them as their source.
void TestPrintFigures::bottomAndFootnoteDiagramsAreWaitedFor()
{
    MarkdownSource::setBlockLimit(1);
    const auto reset = qScopeGuard([] { MarkdownSource::setBlockLimit(-1); });
    const auto emptyCache = [] {
        DiagramNotifier::setCacheLimitKiB(0);
        DiagramNotifier::setCacheLimitKiB(64 * 1024);
    };
    const auto settle = [&](MarkdownSource &source) {
        source.paginate(content);
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     source.picturesArrived();
                                     source.paginate(content);
                                     return !source.isPending();
                                 }()),
                                 30000);
    };
    // At the bottom.
    {
        MarkdownSource::Options o = options();
        const QString text = QStringLiteral("First paragraph.\n\n```mermaid\nflowchart LR\n  A[Start] --> B[End]\n```\n\n")
                             + QStringLiteral("Text on later pages.\n\n").repeated(170);
        MarkdownSource source(text, o);
        settle(source);
        QCOMPARE(source.items().size(), 1);
        ItemChoices choice;
        choice.id = source.items().constFirst().id;
        choice.where = FigurePlace::Bottom;
        o.items = {choice};
        source.setOptions(o);
        settle(source);
        const int page = source.items().constFirst().page;
        bool bottom = false;
        for (const MarkdownSource::Placed &placed : source.pageContents(page))
            bottom = bottom || (placed.item == 0 && placed.bottom);
        QVERIFY(bottom);
        renderPage(letter(), {}, source, source.pageCount() - 1, 300); // (Its block let go.)
        emptyCache();
        HeldPool held;
        QVERIFY(source.pageWaits(page));
        for (const int key : source.paintedKeys(page))
            QVERIFY2(source.pageKeys(page).contains(key), qPrintable(QString::number(key)));
    }
    // Footnotes at the foot of a page are among what it waits for too.
    // (A footnote's code fence prints as code: a note never draws a diagram.)
    {
        MarkdownSource::Options o = options();
        o.footnotesAtPageBottom = true;
        const QString text = QStringLiteral("A sentence with a note.[^d]\n\n") + QStringLiteral("Text on later pages.\n\n").repeated(170)
                             + QStringLiteral("[^d]: The plan:\n\n    ```mermaid\n    flowchart LR\n      Hut --> Ridge\n    ```\n");
        MarkdownSource source(text, o);
        source.paginate(content);
        QVERIFY(!source.isPending());
        const QList<int> keys = source.pageKeys(0);
        QVERIFY(std::any_of(keys.begin(), keys.end(), [](int key) { return key < 0; }));
        QVERIFY(!source.pageWaits(0));
        for (const int key : source.paintedKeys(0))
            QVERIFY2(keys.contains(key), qPrintable(QString::number(key)));
    }
}

// A page whose diagrams alone are past the limits on blocks and pictures
// kept (and on the diagrams' cache): held whole while it is checked, so
// that it is ready once its diagrams are drawn, not let go as they come
// and waited for for ever.
void TestPrintFigures::pagePastTheLimitsIsStillReady()
{
    QString text;
    for (int i = 0; i < 8; ++i)
        text += QStringLiteral("```mermaid\nflowchart LR\n  A%1[\"%2\"] --> B%1\n```\n\n").arg(i).arg(QString(300, u'W'));
    const auto reset = qScopeGuard([] {
        MarkdownSource::setBlockLimit(-1);
        MarkdownSource::setPictureLimitKiB(-1);
        DiagramNotifier::setCacheLimitKiB(64 * 1024);
    });
    MarkdownSource source(text, options());
    source.paginate(content);
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                 source.picturesArrived();
                                 source.paginate(content);
                                 return !source.isPending();
                             }()),
                             60000);
    QCOMPARE(source.pageCount(), 1);
    const qsizetype one = source.pictureBytes() / 8;
    QVERIFY(one > 0);
    // Room for one block, one drawing's pictures, and a drawing and a half
    // in the cache, which is emptied.
    MarkdownSource::setBlockLimit(1);
    MarkdownSource::setPictureLimitKiB(int(one / 1024));
    DiagramNotifier::setCacheLimitKiB(0);
    DiagramNotifier::setCacheLimitKiB(int(one * 3 / 2 / 1024));
    QTRY_VERIFY_WITH_TIMEOUT(!source.pageWaits(0), 30000);
    QVERIFY(!source.pageWaits(0));
}

namespace {

// Pictures on 127.0.0.1: /N.png is a 900 x 700 PNG of a colour of its own.
class PictureServer : public QObject
{
public:
    PictureServer()
    {
        QVERIFY(m_server.listen(QHostAddress::LocalHost, 0));
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                socket->setParent(&m_server);
                auto buffer = std::make_shared<QByteArray>();
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                    buffer->append(socket->readAll());
                    if (!buffer->contains("\r\n\r\n"))
                        return;
                    const QByteArray path = buffer->left(buffer->indexOf("\r\n")).split(' ').value(1);
                    buffer->clear();
                    ++requests;
                    const int n = path.mid(1, path.indexOf('.') - 1).toInt();
                    QImage image(900, 700, QImage::Format_RGB32);
                    image.fill(QColor::fromHsv((n * 37) % 360, 200, 120 + n % 100));
                    QByteArray png;
                    QBuffer out(&png);
                    out.open(QIODevice::WriteOnly);
                    image.save(&out, "PNG");
                    socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: image/png\r\nContent-Length: "
                                  + QByteArray::number(png.size()) + "\r\n\r\n" + png);
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }
    QString url(int n) const { return QStringLiteral("http://127.0.0.1:%1/%2.png").arg(m_server.serverPort()).arg(n); }
    int requests = 0;

private:
    QTcpServer m_server;
};

} // namespace

// Downloaded pictures: within the bytes of decoded pictures the pages keep
// like files (they could not be let go: they counted as held, past the
// limit), decoded again when painted from what was downloaded, even once
// the downloads' cache has lost them; the pages the same.
void TestPrintFigures::downloadedPicturesHeldAreBounded()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto cleanup = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
        MarkdownSource::setPictureLimitKiB(-1);
    });
    PictureServer server;
    const int count = 16;
    QString text;
    for (int i = 0; i < count; ++i)
        text += QStringLiteral("![Photo %1](%2)\n\n").arg(i).arg(server.url(i)) + paragraph(i, 30) + QStringLiteral("\n\n");
    MarkdownSource::Options o = options();
    o.remoteImages = true;
    const auto settle = [&](MarkdownSource &source) {
        source.paginate(content);
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     source.picturesArrived();
                                     source.paginate(content);
                                     return !source.isPending();
                                 }()),
                                 20000);
    };
    MarkdownSource whole(text, o);
    settle(whole);
    QCOMPARE(server.requests, count);
    // (Each is 900x700 = ~2.4 MiB un-upscaled: ~38 MiB in all.)
    const int limitKiB = 16 * 1024;
    QVERIFY(whole.pictureBytes() > qsizetype(limitKiB) * 1024);
    MarkdownSource::setPictureLimitKiB(limitKiB);
    MarkdownSource source(text, o);
    settle(source);
    DocumentInfo info;
    for (int page = 0; page < source.pageCount(); ++page)
        renderPage(letter(), info, source, page, 300);
    qInfo("pictures held: %lld KiB (limit %d KiB)", qlonglong(source.pictureBytes() / 1024), limitKiB);
    QVERIFY2(source.pictureBytes() <= qsizetype(limitKiB) * 1024, qPrintable(QString::number(source.pictureBytes() / 1024)));
    QCOMPARE(source.pageCount(), whole.pageCount());
    // The downloads forgotten: the pages as they were, nothing downloaded again.
    RemoteImages::instance().clear();
    for (int page = 0; page < source.pageCount(); ++page)
        QCOMPARE(renderPage(letter(), info, source, page, 300), renderPage(letter(), info, whole, page, 300));
    QVERIFY(source.pictureBytes() <= qsizetype(limitKiB) * 1024);
    QCOMPARE(server.requests, count);
}

QTEST_MAIN(TestPrintFigures)
#include "test_print_figures.moc"


