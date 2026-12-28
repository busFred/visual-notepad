// Printing pictures that stand together: their rows on the page ("Pictures
// that stand together" in the Print window, and each group's own choices),
// their letters, numbers and mentions, pictures taken out of a group, the
// ready-made sets, and dragging them on the page. Set VN_SCREENSHOT_DIR to
// also save pages and the window.
#include "Settings.h"
#include "PrefWidgets.h"
#include "Theme.h"
#include "markdown/PictureLayout.h"
#include "print/MarkdownPrint.h"
#include "print/PagePreview.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"
#include "print/PrintSetCards.h"
#include "print/PrintSettings.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPdfWriter>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

using namespace vn;
using namespace vn::print;
using Item = MarkdownSource::Item;
using Group = MarkdownSource::Group;

namespace {

PageSetup pageOf(QPageSize::PageSizeId size = QPageSize::Letter, QPageLayout::Orientation orientation = QPageLayout::Portrait)
{
    PageSetup setup;
    setup.paper = QPageSize(size);
    setup.orientation = orientation;
    return setup;
}

QString paragraph(int n, int words = 60)
{
    QStringList list;
    for (int i = 0; i < words; ++i)
        list.append(i % 9 == 0 ? QStringLiteral("p%1w%2").arg(n).arg(i) : QStringLiteral("lorem"));
    return list.join(u' ') + QStringLiteral("\n\n");
}

// A chart: axes and lines in one of a few colours, so that pictures are told apart.
void makeChart(const QString &path, int width, int height, int hue)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor::fromHsv(hue, 30, 255));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal u = height / 100.0;
    painter.setPen(QPen(QColor(60, 60, 60), 1.5 * u));
    painter.drawLine(QPointF(10 * u, 8 * u), QPointF(10 * u, height - 12 * u));
    painter.drawLine(QPointF(10 * u, height - 12 * u), QPointF(width - 6 * u, height - 12 * u));
    painter.setPen(QPen(QColor::fromHsv(hue, 200, 170), 3 * u));
    QPolygonF line;
    for (int i = 0; i <= 12; ++i)
        line << QPointF(10 * u + (width - 18 * u) * i / 12, height - 14 * u - (height - 30 * u) * qAbs(std::sin(i * 0.5 + hue)));
    painter.drawPolyline(line);
    painter.end();
    QVERIFY(image.save(path));
}

} // namespace

class TestPrintGroups : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();

    void rowsOnPaper_data();
    void rowsOnPaper();
    void sharesOfARow();
    void fullSizeIsAsBefore();
    void badgesAreNoGroup();
    void sideBySideOnThePage();
    void largeEnough();
    void lettersStayWithPlaces();
    void aGroupIsOneFigure();
    void takenOutAndBack();
    void picturesOfOneParagraph();
    void widthAndAlignment();
    void whereAGroupGoes();
    void breaksBetweenRows_data();
    void breaksBetweenRows();
    void ownPage();
    void choicesSurviveChanges();
    void theSamePictureTwice();
    void otherPageBreaksKeepThePlaces();
    void picturesThatAreNoFigure();
    void settingsRoundTrip();
    void sets();
    void sketchIsWhereTheyGo();
    void fullResolutionInPdf();
    void remotePicturesAreNotLoaded();
    void aHundredPictures();

    void cleanup();
    void setCards();
    void setsAreNotShownWithoutGroups();
    void windowOpensBeforeTheCards();
    void listOfAGroup();
    void groupChoices();
    void pictureChoices();
    void resetGroup();
    void undoShowsTheGroup();
    void clickChooses();
    void dragAGap();
    void dragOntoAnother();
    void dragOutAndBack();
    void dragASide();
    void dragToTopAndBottom();
    void theResultIsShownWhileDragging();
    void escapeCancels();
    void pointerShowsWhatCanBeDragged();
    void keysOnThePage();
    void theDocumentStaysAsItIs();
    void screenshots();

private:
    std::unique_ptr<PrintDialog> open(const QString &text, bool figures = true, const QString &path = {}) const;
    static void settle(PrintDialog *dialog);
    static void cardsReady(PrintDialog *dialog);
    static PagePreview *page(PrintDialog *dialog) { return static_cast<PagePreview *>(dialog->previewWidget()); }
    // A place on the content of the page shown, in points, in the widget.
    static QPoint at(PrintDialog *dialog, const QPointF &content);
    static void drag(PrintDialog *dialog, const QPointF &from, const QPointF &to, bool release = true);
    static QStringList rows(PrintDialog *dialog);
    void shoot(QWidget *widget, const QString &name) const;
    MarkdownSource::Options options(const PageSetup &page = pageOf(), int columns = 1) const
    {
        MarkdownSource::Options o;
        o.paper = page.paperSize();
        o.margins = page.margin();
        o.columns = columns;
        o.baseDirectory = m_dir.path();
        o.picturesTogether = PicturesOnPaper::SideBySide;
        return o;
    }
    QImage paint(const MarkdownSource &source, int page, const QSizeF &content, qreal scale = 1.5) const
    {
        QImage image((content * scale).toSize(), QImage::Format_RGB32);
        image.fill(Qt::white);
        QPainter painter(&image);
        painter.scale(scale, scale);
        painter.setClipRect(QRectF(QPointF(), content));
        source.paintPage(painter, page);
        return image;
    }
    void shoot(const MarkdownSource &source, const QSizeF &content, const QString &name) const
    {
        const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
        if (dir.isEmpty())
            return;
        const int pages = qMin(source.pageCount(), 4);
        QImage sheet(int(pages * (content.width() * 1.5 + 30)) + 30, int(content.height() * 1.5) + 60, QImage::Format_RGB32);
        sheet.fill(QColor(0xc8, 0xc8, 0xc8));
        QPainter painter(&sheet);
        for (int p = 0; p < pages; ++p)
            painter.drawImage(QPointF(30 + p * (content.width() * 1.5 + 30), 30), paint(source, p, content));
        painter.end();
        QVERIFY(sheet.save(QDir(dir).filePath(name + QStringLiteral(".png"))));
    }
    // "a.png", ...: 640 x 480 but b (900 x 500), c (300 x 500) and wide (1600 x 1000).
    QTemporaryDir m_dir;
    const QString m_four = QStringLiteral("![First](a.png)\n\n![Second](d.png)\n\n![Third](e.png)\n\n![Fourth](f.png)\n\n");
};

void TestPrintGroups::initTestCase()
{
    QVERIFY(m_dir.isValid());
    const QDir dir(m_dir.path());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
    makeChart(dir.filePath(QStringLiteral("a.png")), 640, 480, 210);
    makeChart(dir.filePath(QStringLiteral("b.png")), 900, 500, 30);
    makeChart(dir.filePath(QStringLiteral("c.png")), 300, 500, 120);
    makeChart(dir.filePath(QStringLiteral("d.png")), 640, 480, 0);
    makeChart(dir.filePath(QStringLiteral("e.png")), 640, 480, 280);
    makeChart(dir.filePath(QStringLiteral("f.png")), 640, 480, 60);
    makeChart(dir.filePath(QStringLiteral("wide.png")), 1600, 1000, 170);
    makeChart(dir.filePath(QStringLiteral("small.png")), 90, 20, 170);
}

void TestPrintGroups::rowsOnPaper_data()
{
    QTest::addColumn<QList<QSizeF>>("own");
    QTest::addColumn<int>("perRow");
    QTest::addColumn<qreal>("least");
    QTest::addColumn<QList<int>>("rows"); // Pictures in each
    const QSizeF usual(640, 480);
    QTest::newRow("small ones allowed: a full row") << QList<QSizeF>{usual, usual, usual} << 0 << 85.0 << QList<int>{3};
    QTest::newRow("large enough: two and one") << QList<QSizeF>{usual, usual, usual} << 0 << 170.0 << QList<int>{2, 1};
    QTest::newRow("four: two and two") << QList<QSizeF>{usual, usual, usual, usual} << 0 << 170.0 << QList<int>{2, 2};
    QTest::newRow("by choice") << QList<QSizeF>{usual, usual, usual, usual} << 3 << 170.0 << QList<int>{3, 1};
    QTest::newRow("one per row") << QList<QSizeF>{usual, usual} << 1 << 85.0 << QList<int>{1, 1};
    QTest::newRow("small as they are") << QList<QSizeF>{{60, 60}, {60, 60}, {60, 60}} << 0 << 170.0 << QList<int>{3};
    QTest::newRow("one not known") << QList<QSizeF>{usual, {}} << 0 << 85.0 << QList<int>{2};
    QTest::newRow("none") << QList<QSizeF>{} << 0 << 85.0 << QList<int>{};
    QTest::newRow("a very wide one") << QList<QSizeF>{{4000, 100}, usual, usual} << 0 << 170.0 << QList<int>{1, 2};
}

void TestPrintGroups::rowsOnPaper()
{
    QFETCH(QList<QSizeF>, own);
    QFETCH(int, perRow);
    QFETCH(qreal, least);
    QFETCH(QList<int>, rows);
    together::PaperOptions o;
    o.width = 468;
    o.gap = 10;
    o.perRow = perRow;
    o.least = least;
    o.mostHeight = 600;
    o.captionHeight = [](int, qreal) { return 14.0; };
    const together::Layout layout = together::layOutOnPaper({own.begin(), own.end()}, o);
    QList<int> counts;
    for (const together::Row &row : layout.rows)
        counts.append(row.last - row.first + 1);
    QCOMPARE(counts, rows);
    QCOMPARE(layout.cells.size(), size_t(own.size()));
    for (size_t i = 0; i < layout.cells.size(); ++i) {
        const together::Cell &cell = layout.cells[i];
        QVERIFY(cell.picture.left() >= -0.01 && cell.picture.right() <= o.width + 0.01);
        // As its file: never cut or squeezed.
        if (!own.at(qsizetype(i)).isEmpty())
            QVERIFY(qAbs(cell.picture.width() / cell.picture.height() - own.at(qsizetype(i)).width() / own.at(qsizetype(i)).height()) < 0.02 * own.at(qsizetype(i)).width() / own.at(qsizetype(i)).height());
        QVERIFY(cell.caption.top() >= cell.picture.bottom() - 0.01);
        QVERIFY(cell.caption.bottom() <= layout.rows[size_t(cell.row)].bottom + 0.01);
        if (i > 0 && layout.cells[i - 1].row == cell.row)
            QVERIFY(cell.picture.left() - layout.cells[i - 1].picture.right() >= o.gap - 1.01);
    }
}

void TestPrintGroups::sharesOfARow()
{
    together::PaperOptions o;
    o.width = 410;
    o.gap = 10;
    o.least = 85;
    o.shares = {0.7, 0.3};
    const std::vector<QSizeF> own = {{640, 480}, {640, 480}};
    together::Layout layout = together::layOutOnPaper(own, o);
    QCOMPARE(layout.rows.size(), size_t(1));
    QVERIFY(qAbs(layout.cells[0].picture.width() - 280) <= 1);
    QVERIFY(qAbs(layout.cells[1].picture.width() - 120) <= 1);
    // One of them: the other has the rest.
    o.shares = {0, 0.25};
    layout = together::layOutOnPaper(own, o);
    QVERIFY(qAbs(layout.cells[1].picture.width() - 100) <= 1);
    QVERIFY(qAbs(layout.cells[0].picture.width() - 300) <= 1);
    // The whole width: a row of its own.
    o.shares = {1, 0};
    QCOMPARE(together::layOutOnPaper(own, o).rows.size(), size_t(2));
}

void TestPrintGroups::fullSizeIsAsBefore()
{
    // With the first set the pages are as if there were no groups.
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    o.picturesTogether = PicturesOnPaper::FullSize;
    MarkdownSource source(paragraph(1) + m_four + paragraph(2), o);
    source.paginate(content);
    QCOMPARE(source.groups().size(), 1);
    const Group group = source.groups().constFirst();
    QVERIFY(!group.sideBySide);
    QCOMPARE(group.pictures, (QList<int>{0, 1, 2, 3}));
    QCOMPARE(group.page, source.items().constFirst().page);
    for (const Item &item : source.items()) {
        QCOMPARE(item.group, 0);
        QCOMPARE(item.placeInGroup, -1);
        QVERIFY(item.rect.width() > 300);
        QVERIFY(item.letter.isEmpty());
    }
    QVERIFY(source.gapsOn(0).isEmpty());
    // And after a while side by side, the same again.
    QList<QImage> before;
    for (int p = 0; p < source.pageCount(); ++p)
        before.append(paint(source, p, content));
    source.setOptions(options());
    source.paginate(content);
    QVERIFY(source.pageCount() < before.size());
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.pageCount(), int(before.size()));
    for (int p = 0; p < source.pageCount(); ++p)
        QCOMPARE(paint(source, p, content), before.at(p));
}

void TestPrintGroups::badgesAreNoGroup()
{
    MarkdownSource source(QStringLiteral("![a](small.png) ![b](small.png) ![c](small.png)\n\n") + paragraph(1), options());
    const QSizeF content = pageOf().contentRect().size();
    source.paginate(content);
    QVERIFY(source.groups().isEmpty());
    // Nor are pictures none of which is there.
    MarkdownSource gone(QStringLiteral("![a](gone1.png)\n\n![b](gone2.png)\n\n") + paragraph(1), options());
    gone.paginate(content);
    QVERIFY(gone.groups().isEmpty());
}

void TestPrintGroups::sideBySideOnThePage()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource source(paragraph(1) + m_four + paragraph(2), options());
    source.paginate(content);
    shoot(source, content, QStringLiteral("page-side-by-side"));
    QCOMPARE(source.pageCount(), 1);
    QCOMPARE(source.groups().size(), 1);
    const Group group = source.groups().constFirst();
    QVERIFY(group.sideBySide);
    QCOMPARE(group.page, 0);
    QCOMPARE(group.parts.size(), 1);
    QList<QRectF> rects;
    for (const Item &item : source.items()) {
        QCOMPARE(item.page, 0);
        QVERIFY(!item.rect.isEmpty());
        QVERIFY(group.parts.constFirst().rect.contains(item.rect.adjusted(1, 1, -1, -1)));
        for (const QRectF &other : std::as_const(rects))
            QVERIFY(!other.intersects(item.rect.adjusted(1, 1, -1, -1)));
        rects.append(item.rect);
    }
    // The row is as wide as the column, its pictures equally high.
    const Item &first = source.items().at(0);
    const Item &second = source.items().at(1);
    QCOMPARE(first.groupRow, second.groupRow);
    QVERIFY(qAbs(first.rect.height() - second.rect.height()) < 1);
    // What is painted is where they are said to be: the picture's own colour.
    const QImage page = paint(source, 0, content, 2);
    for (qsizetype i = 0; i < 4; ++i) {
        const QRectF rect = source.items().at(i).rect;
        const QColor inside = page.pixelColor(((rect.topRight() + QPointF(-3, 3)) * 2).toPoint());
        const int hues[] = {210, 0, 280, 60};
        QVERIFY2(qAbs(inside.hue() - hues[i]) < 6, qPrintable(QStringLiteral("%1: %2").arg(i).arg(inside.name())));
    }
    // Between each two side by side, a gap to drag.
    const QList<MarkdownSource::Gap> gaps = source.gapsOn(0);
    QVERIFY(gaps.size() >= 2);
    for (const MarkdownSource::Gap &gap : gaps) {
        QVERIFY(gap.rect.width() > 8 && gap.rect.width() < 12);
        QCOMPARE(source.items().at(gap.left).groupRow, source.items().at(gap.right).groupRow);
    }
    // The document's own text is untouched, and the lines still lead to the page.
    QCOMPARE(source.pageAt(source.items().at(3).firstLine), 0);
}

void TestPrintGroups::largeEnough()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    o.picturesTogether = PicturesOnPaper::LargeEnough;
    MarkdownSource source(m_four, o);
    source.paginate(content);
    for (const Item &item : source.items())
        QVERIFY(std::sqrt(item.rect.width() * item.rect.height()) >= MarkdownSource::largeEnough);
    QCOMPARE(source.groups().constFirst().mostPerRow, 2);
    // In two columns there is no room for two of them.
    o.columns = 2;
    source.setOptions(o);
    source.paginate(QSizeF(content.width(), content.height()));
    QCOMPARE(source.groups().constFirst().mostPerRow, 1);
    // By choice there is.
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.perRow = 3;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().mostPerRow, 3);
    c = {};
    c.id = source.groups().constFirst().id;
    c.together = PicturesOnPaper::SideBySide;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().mostPerRow, 2);
}

void TestPrintGroups::lettersStayWithPlaces()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(m_four, o);
    source.paginate(content);
    const auto letters = [&] {
        QString text;
        for (const Item &item : source.items())
            text += item.letter;
        return text;
    };
    QCOMPARE(letters(), QStringLiteral("abcd"));
    // Another order: the letters are the places', not the pictures'.
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.order = {source.items().at(3).id, source.items().at(0).id, source.items().at(1).id, source.items().at(2).id};
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(letters(), QStringLiteral("bcda"));
    QCOMPARE(source.groups().constFirst().shown, (QList<int>{3, 0, 1, 2}));
    QVERIFY(source.items().at(3).rect.left() < source.items().at(0).rect.left());
    // One the order does not know (added since) goes after the one before it.
    c.order = {source.items().at(3).id, source.items().at(0).id, QStringLiteral("figure-9-ffffffff"), source.items().at(2).id};
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().shown, (QList<int>{3, 0, 1, 2}));
    c.letters = false;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(letters(), QString());
}

void TestPrintGroups::aGroupIsOneFigure()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    o.numberFigures = true;
    o.mentionMoved = true;
    // Text until the group does not fit under it: it moves on, and is mentioned.
    QString text;
    std::unique_ptr<MarkdownSource> made;
    int before = 0;
    for (int words = 100; words < 1000; words += 20) {
        text = QStringLiteral("![One](a.png)\n\n") + paragraph(2, words) + QStringLiteral("The last before it.\n\n") + m_four
               + paragraph(4, 40) + QStringLiteral("![After](b.png)\n\n") + paragraph(5);
        made = std::make_unique<MarkdownSource>(text, o);
        made->paginate(content);
        before = made->pageAt(int(text.indexOf(QStringLiteral("The last before it"))));
        if (made->groups().constFirst().page > before)
            break;
    }
    MarkdownSource &source = *made;
    QCOMPARE(source.groups().constFirst().page, before + 1);
    shoot(source, content, QStringLiteral("page-numbered-group"));
    QCOMPARE(source.items().size(), 6);
    QCOMPARE(source.items().at(0).number, 1);
    QCOMPARE(source.groups().constFirst().number, 2);
    for (int i = 1; i <= 4; ++i) {
        QCOMPARE(source.items().at(i).number, 0);
        QCOMPARE(source.items().at(i).letter, QString(QChar(u'a' + i - 1)));
        QCOMPARE(source.items().at(i).page, source.groups().constFirst().page);
    }
    QCOMPARE(source.items().at(5).number, 3);
    // Mentioned after the text before it, which is on the page before.
    QVERIFY(paint(source, before, content) != [&] {
        MarkdownSource::Options quiet = o;
        quiet.mentionMoved = false;
        MarkdownSource other(text, quiet);
        other.paginate(content);
        return paint(other, before, content);
    }());
    // Taken out, a picture has its own number, and is no part.
    ItemChoices out = source.choicesFor(4);
    out.outOfGroup = true;
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.caption = QStringLiteral("All of the runs");
    o.items = {out, c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().number, 2);
    QCOMPARE(source.groups().constFirst().caption, QStringLiteral("All of the runs"));
    QCOMPARE(source.items().at(4).number, 3);
    QCOMPARE(source.items().at(5).number, 4);
    // Not numbered by choice.
    c.number = false;
    o.items = {out, c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().number, 0);
    QCOMPARE(source.items().at(4).number, 2);
}

void TestPrintGroups::takenOutAndBack()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(paragraph(1, 20) + m_four + paragraph(2, 20), o);
    source.paginate(content);
    const QImage before = paint(source, 0, content);
    const QStringList ids = {source.items().at(0).id, source.items().at(1).id, source.items().at(2).id, source.items().at(3).id};
    for (const int out : {0, 1, 3}) {
        ItemChoices c;
        c.id = ids.at(out);
        c.outOfGroup = true;
        o.items = {c};
        source.setOptions(o);
        source.paginate(content);
        shoot(source, content, QStringLiteral("page-taken-out-%1").arg(out));
        QCOMPARE(source.items().size(), 4);
        const Group group = source.groups().constFirst();
        QCOMPARE(group.shown.size(), 3);
        QVERIFY(!group.shown.contains(out));
        const Item &alone = source.items().at(out);
        QCOMPARE(alone.id, ids.at(out));
        QCOMPARE(alone.placeInGroup, -1);
        QVERIFY(alone.page >= 0);
        QVERIFY(alone.rect.width() > source.items().at(2).rect.width());
        // The first of the document prints before the others, the rest after.
        const Item &other = source.items().at(2);
        QVERIFY(out == 0 ? alone.rect.bottom() <= other.rect.top() + 1
                         : alone.page > other.page || alone.rect.top() >= other.rect.bottom() - 1);
        o.items = {};
        source.setOptions(o);
        source.paginate(content);
        QCOMPARE(source.groups().constFirst().shown.size(), 4);
        QCOMPARE(paint(source, 0, content), before);
    }
    // All of them out: as if each stood alone.
    for (const QString &id : ids) {
        ItemChoices c;
        c.id = id;
        c.outOfGroup = true;
        o.items.append(c);
    }
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(source.groups().constFirst().shown.isEmpty());
    for (const Item &item : source.items())
        QVERIFY(item.page >= 0 && item.rect.width() > 300);
}

void TestPrintGroups::picturesOfOneParagraph()
{
    const QSizeF content = pageOf().contentRect().size();
    const QString text = paragraph(1, 20) + QStringLiteral("![First](a.png) ![Second](d.png)\n![Third](e.png)\n\n![Fourth](f.png)\n\n")
                         + paragraph(2, 20) + QStringLiteral("![Last](b.png)\n\n");
    MarkdownSource::Options o = options();
    o.picturesTogether = PicturesOnPaper::FullSize;
    MarkdownSource source(text, o);
    source.paginate(content);
    QCOMPARE(source.items().size(), 5);
    // The ids of those a paragraph has first are as they always were.
    QVERIFY(source.items().at(0).id.startsWith(QLatin1String("figure-1-")));
    QVERIFY(source.items().at(1).id.startsWith(QLatin1String("figure-1.2-")));
    QVERIFY(source.items().at(3).id.startsWith(QLatin1String("figure-2-")));
    QVERIFY(source.items().at(4).id.startsWith(QLatin1String("figure-3-")));
    QCOMPARE(source.items().at(1).documentCaption, QStringLiteral("Second"));
    o.picturesTogether = PicturesOnPaper::SideBySide;
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().shown, (QList<int>{0, 1, 2, 3}));
    for (const Item &item : source.items())
        QVERIFY(!item.rect.isEmpty());
    // Any of them taken out prints on its own.
    for (const int out : {0, 1, 2}) {
        ItemChoices c;
        c.id = source.items().at(out).id;
        c.outOfGroup = true;
        o.items = {c};
        source.setOptions(o);
        source.paginate(content);
        shoot(source, content, QStringLiteral("page-one-paragraph-out-%1").arg(out));
        QCOMPARE(source.groups().constFirst().shown.size(), 3);
        QVERIFY(source.items().at(out).rect.width() > 300);
        const int hues[] = {210, 0, 280};
        const Item &item = source.items().at(out);
        const QImage page = paint(source, item.page, content, 2);
        const QColor inside = page.pixelColor(((item.rect.topRight() + QPointF(-3, 3)) * 2).toPoint());
        QVERIFY2(qAbs(inside.hue() - hues[out]) < 6, qPrintable(inside.name()));
    }
}

void TestPrintGroups::widthAndAlignment()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(m_four, o);
    source.paginate(content);
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.width = FigureWidth::Percent;
    c.widthPercent = 60;
    c.align = ItemAlign::Right;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    Group group = source.groups().constFirst();
    QCOMPARE(group.widthPercent, 60);
    QVERIFY(qAbs(group.parts.constFirst().rect.right() - content.width()) < 2);
    QVERIFY(group.parts.constFirst().rect.width() < content.width() * 0.61);
    // One picture's width: the others of its row have what it leaves.
    const Item first = source.items().at(0);
    ItemChoices wide = source.choicesFor(0);
    wide.width = FigureWidth::Percent;
    wide.widthPercent = 65;
    c.width = FigureWidth::Automatic;
    c.perRow = 2;
    o.items = {c, wide};
    source.setOptions(o);
    source.paginate(content);
    const QRectF a = source.items().at(0).rect;
    const QRectF b = source.items().at(1).rect;
    QVERIFY(qAbs(a.width() / (a.width() + b.width()) - 0.65) < 0.01);
    QVERIFY(qAbs(b.right() - content.width()) < 2);
    QCOMPARE(source.items().at(0).widthPercent, 65);
    // Not the same height, then: the feet are.
    QVERIFY(qAbs(a.bottom() - b.bottom()) < 1);
    // The space between them.
    c.space = GroupSpace::Wide;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(qAbs(source.gapsOn(0).constFirst().rect.width() - 20) < 1);
}

void TestPrintGroups::whereAGroupGoes()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    const QString text = paragraph(1) + m_four + paragraph(2) + paragraph(3) + paragraph(4);
    MarkdownSource source(text, o);
    source.paginate(content);
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.perRow = 2;
    c.where = FigurePlace::Top;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(source.groups().constFirst().parts.constFirst().rect.top() < 12);
    c.where = FigurePlace::Bottom;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(source.groups().constFirst().parts.constFirst().rect.bottom() > content.height() - 40);
}

void TestPrintGroups::breaksBetweenRows_data()
{
    QTest::addColumn<int>("size");
    QTest::addColumn<bool>("landscape");
    QTest::addColumn<int>("columns");
    QTest::addColumn<bool>("numbered");
    for (const bool numbered : {false, true}) {
        for (int columns = 1; columns <= 2; ++columns) { // (The Print window has no more.)
            for (const bool landscape : {false, true}) {
                QTest::addRow("%s%d columns, Letter%s", numbered ? "numbered, " : "", columns, landscape ? " landscape" : "")
                    << int(QPageSize::Letter) << landscape << columns << numbered;
                QTest::addRow("%s%d columns, A4%s", numbered ? "numbered, " : "", columns, landscape ? " landscape" : "")
                    << int(QPageSize::A4) << landscape << columns << numbered;
            }
        }
    }
}

void TestPrintGroups::breaksBetweenRows()
{
    QFETCH(int, size);
    QFETCH(bool, landscape);
    QFETCH(int, columns);
    QFETCH(bool, numbered);
    const PageSetup page = pageOf(QPageSize::PageSizeId(size), landscape ? QPageLayout::Landscape : QPageLayout::Portrait);
    const QSizeF content = page.contentRect().size();
    MarkdownSource::Options o = options(page, columns);
    o.numberFigures = numbered;
    o.picturesTogether = PicturesOnPaper::LargeEnough;
    QString text = paragraph(1);
    for (int i = 0; i < 11; ++i)
        text += QStringLiteral("![Picture %1 with a caption](%2.png)\n\n").arg(i).arg("abcdef"[i % 6]);
    text += paragraph(2);
    MarkdownSource source(text, o);
    source.paginate(content);
    shoot(source, content, QStringLiteral("pages-") + QString::fromLatin1(QTest::currentDataTag()).replace(QStringLiteral(", "), QStringLiteral("-")).replace(u' ', u'-'));
    const Group group = source.groups().constFirst();
    QCOMPARE(group.shown.size(), 11);
    QVERIFY(group.parts.size() > 1);
    // All of each picture is on one page, inside it, in its part, with its
    // text; pictures of a row are on one page.
    for (qsizetype i = 0; i < group.shown.size(); ++i) {
        const Item &item = source.items().at(group.shown.at(i));
        QVERIFY(item.page >= 0);
        QVERIFY2(QRectF(QPointF(), content).adjusted(-1, -1, 1, 1).contains(item.rect), qPrintable(QStringLiteral("%1").arg(i)));
        QVERIFY(std::any_of(group.parts.cbegin(), group.parts.cend(), [&](const Group::Part &part) {
            return part.page == item.page && part.rect.contains(item.rect.adjusted(1, 1, -1, 1));
        }));
        if (i > 0) {
            const Item &before = source.items().at(group.shown.at(i - 1));
            QVERIFY(item.page >= before.page);
            if (item.groupRow == before.groupRow)
                QCOMPARE(item.page, before.page);
        }
    }
    for (const Group::Part &part : group.parts)
        QVERIFY(QRectF(QPointF(), content).adjusted(-1, -1, 1, 1).contains(part.rect));
}

void TestPrintGroups::ownPage()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(paragraph(1) + m_four + paragraph(2), o);
    source.paginate(content);
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.where = FigurePlace::OwnPage;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.pageCount(), 2);
    QCOMPARE(source.groups().constFirst().page, 1);
    for (const Item &item : source.items())
        QCOMPARE(item.page, 1);
    c.perRow = 1; // More than a page of them.
    c.width = FigureWidth::Full;
    o.items = {c};
    source.setOptions(o);
    source.paginate(content);
    QVERIFY(source.pageCount() > 2);
    for (const Item &item : source.items())
        QVERIFY(item.page >= 1 && QRectF(QPointF(), content).adjusted(-1, -1, 1, 1).contains(item.rect));
}

void TestPrintGroups::choicesSurviveChanges()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(m_four, o);
    source.paginate(content);
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.perRow = 1;
    for (const int item : source.groups().constFirst().pictures)
        c.members.append(source.items().at(item).id);
    c.order = {c.members.at(1), c.members.at(0), c.members.at(2), c.members.at(3)};
    ItemChoices out;
    out.id = c.members.at(3);
    out.outOfGroup = true;
    o.items = {c, out};
    const auto check = [&](const QString &text, qsizetype shown, const char *what) {
        MarkdownSource changed(text, o);
        changed.paginate(content);
        const Group &group = changed.groups().constLast();
        QVERIFY2(changed.groupChoicesFor(int(changed.groups().size()) - 1).perRow == 1, what);
        QVERIFY2(group.shown.size() == shown, what);
        QCOMPARE(changed.items().at(group.shown.constFirst()).documentCaption, QStringLiteral("Second"));
    };
    check(m_four, 3, "the same");
    check(QStringLiteral("![b](b.png)\n\n![c](c.png)\n\nText\n\n") + m_four, 3, "another group before it");
    check(m_four + QStringLiteral("![More](b.png)\n\n"), 4, "one more");
    check(QString(m_four).remove(QStringLiteral("![Third](e.png)\n\n")), 2, "one less");
    // A group that is not there any more: nothing of it is used.
    MarkdownSource other(QStringLiteral("![b](b.png)\n\n![c](c.png)\n\n"), o);
    other.paginate(content);
    QCOMPARE(other.groupChoicesFor(0).perRow, 0);
    QCOMPARE(other.options().items.size(), 2);
}

void TestPrintGroups::theSamePictureTwice()
{
    // Second in its paragraph, and first in the next: told apart by where.
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    const QString text = QStringLiteral("![x](a.png) ![y](d.png)\n\n![z](d.png)\n\n");
    MarkdownSource source(text, o);
    source.paginate(content);
    QCOMPARE(source.groups().constFirst().pictures, (QList<int>{0, 1, 2}));
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    for (const QList<int> &order : {QList<int>{1, 0, 2}, QList<int>{2, 0, 1}, QList<int>{0, 2, 1}}) {
        c.order.clear();
        for (const int item : order)
            c.order.append(source.items().at(item).id);
        o.items = {c};
        MarkdownSource again(text, o);
        again.paginate(content);
        QCOMPARE(again.groups().constFirst().shown, order);
        // And with the numbers of all of them changed.
        MarkdownSource moved(QStringLiteral("![w](wide.png)\n\nText\n\n") + text, o);
        moved.paginate(content);
        QCOMPARE(moved.groups().constLast().shown.size(), 3);
    }
}

void TestPrintGroups::otherPageBreaksKeepThePlaces()
{
    // The pages are laid out again, and the group's drawing kept.
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(QStringLiteral("# One\n\n") + m_four + QStringLiteral("# Two\n\n") + paragraph(1), o);
    source.paginate(content);
    const QList<Item> before = source.items();
    const QString summary = source.groups().constFirst().summary;
    const qsizetype gaps = source.gapsOn(0).size();
    QVERIFY(gaps > 0 && !summary.isEmpty());
    const int rendered = source.renderCount();
    o.breakBeforeTopHeading = true;
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(source.pageCount(), 2);
    QCOMPARE(source.renderCount(), rendered);
    QCOMPARE(source.gapsOn(0).size(), gaps);
    QCOMPARE(source.groups().constFirst().summary, summary);
    for (qsizetype i = 0; i < before.size(); ++i) {
        QCOMPARE(source.items().at(i).placeInGroup, before.at(i).placeInGroup);
        QCOMPARE(source.items().at(i).groupRow, before.at(i).groupRow);
        QCOMPARE(source.items().at(i).letter, before.at(i).letter);
        QCOMPARE(source.items().at(i).rect, before.at(i).rect);
    }
}

void TestPrintGroups::picturesThatAreNoFigure()
{
    // Raw HTML that is no figure of the list: no group of nothing either.
    const auto dialog = open(QStringLiteral("<span>\n<img src=\"a.png\">\n<img src=\"d.png\">\n</span>\n\n") + paragraph(1));
    QVERIFY(dialog->items().isEmpty());
    QVERIFY(dialog->groups().isEmpty());
    // Nor after a closing tag, with pictures that are figures beside it.
    for (const char *const before : {"<div align=\"center\">\n\n# Title\n\n</div>\n<p align=\"center\">\n", "</div>\n"}) {
        const auto readme = open(QLatin1String(before) + QStringLiteral("<img src=\"a.png\">\n<img src=\"d.png\">\n</p>\n\n") + paragraph(1)
                                 + QStringLiteral("\n\n![](a.png)\n![](d.png)\n"));
        QCOMPARE(readme->items().size(), 2);
        QCOMPARE(readme->groups().size(), 1);
        QCOMPARE(readme->groups().constFirst().pictures, (QList<int>{0, 1}));
    }
    // A quote in a value without quotes around it starts nothing.
    const auto quote = open(QStringLiteral("<p>\n<img src=\"a.png\" alt=it's>\n<img src=\"d.png\">\n</p>\n"));
    QCOMPARE(quote->items().size(), 2);
    QCOMPARE(quote->groups().size(), 1);
    QCOMPARE(quote->items().constFirst().documentCaption, QStringLiteral("it's"));
}

void TestPrintGroups::settingsRoundTrip()
{
    PrintSettings s;
    s.picturesTogether = PicturesOnPaper::LargeEnough;
    ItemChoices c;
    c.id = QStringLiteral("group-1-aabbccdd");
    c.together = PicturesOnPaper::SideBySide;
    c.perRow = 4;
    c.sameHeight = false;
    c.space = GroupSpace::Wide;
    c.letters = false;
    c.order = {QStringLiteral("figure-2-11111111"), QStringLiteral("figure-1-22222222")};
    c.members = {QStringLiteral("figure-1-22222222"), QStringLiteral("figure-2-11111111")};
    ItemChoices out;
    out.id = QStringLiteral("figure-3-33333333");
    out.outOfGroup = true;
    s.items = QJsonArray{c.toJson(), out.toJson()};
    const PrintSettings back = PrintSettings::fromJson(s.toJson()).value_or(PrintSettings());
    QCOMPARE(back.picturesTogether, PicturesOnPaper::LargeEnough);
    QCOMPARE(back.items.size(), 2);
    QCOMPARE(ItemChoices::fromJson(back.items.at(0).toObject()), c);
    QCOMPARE(ItemChoices::fromJson(back.items.at(1).toObject()), out);
    // Its pictures' ids alone are no choice.
    ItemChoices none;
    none.members = c.members;
    QVERIFY(none.isDefault());
    // A wrong value is no crash and no choice.
    QCOMPARE(picturesTogetherFrom(QStringLiteral("nonsense")), PicturesOnPaper::FullSize);
}

void TestPrintGroups::sets()
{
    PrintSettings s;
    QCOMPARE(setOf(s), std::optional(PrintSet::LargePictures)); // As it always printed
    s.numberFigures = true;
    for (const PrintSet set : printSets) {
        const PrintSettings with = withSet(s, set);
        QCOMPARE(setOf(with), std::optional(set));
        QVERIFY(with.numberFigures); // The rest stays.
    }
    QCOMPARE(withSet(s, PrintSet::Balanced).picturesTogether, PicturesOnPaper::LargeEnough);
    const PrintSettings save = withSet(s, PrintSet::SavePaper);
    QCOMPARE(save.picturesTogether, PicturesOnPaper::SideBySide);
    QCOMPARE(save.columns, 2);
    QCOMPARE(save.margins, QStringLiteral("narrow"));
    s.columns = 3;
    QVERIFY(!setOf(s));
}

void TestPrintGroups::sketchIsWhereTheyGo()
{
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource::Options o = options();
    MarkdownSource source(paragraph(1) + m_four, o);
    source.paginate(content);
    ItemChoices c;
    c.id = source.groups().constFirst().id;
    c.perRow = 2;
    o.items = {c};
    const QList<QRectF> sketch = source.groupSketch(0, 0, o);
    // (The pages stay as they were.)
    QVERIFY(source.options().items.isEmpty());
    source.setOptions(o);
    source.paginate(content);
    QCOMPARE(sketch.size(), 4);
    for (int i = 0; i < 4; ++i) {
        const QRectF rect = source.items().at(i).rect;
        QVERIFY2(qAbs(rect.left() - sketch.at(i).left()) < 1 && qAbs(rect.width() - sketch.at(i).width()) < 1
                     && qAbs(rect.top() - sketch.at(i).top()) < 12,
                 qPrintable(QStringLiteral("%1").arg(i)));
    }
}

void TestPrintGroups::fullResolutionInPdf()
{
    // Two pictures printed small: the PDF has all of their pixels.
    const PageSetup page = pageOf();
    MarkdownSource::Options o = options(page);
    ItemChoices c;
    MarkdownSource source(QStringLiteral("![One](wide.png)\n\n![Two](a.png)\n\n![Three](d.png)\n\n"), o);
    source.paginate(page.contentRect().size());
    QCOMPARE(source.pageCount(), 1);
    QVERIFY(source.items().constFirst().rect.width() < 300);
    const QString path = m_dir.filePath(QStringLiteral("full.pdf"));
    {
        QPdfWriter writer(path);
        writer.setPageSize(page.paper);
        writer.setResolution(1200);
        QPainter painter(&writer);
        painter.scale(1200 / 72.0, 1200 / 72.0);
        source.paintPage(painter, 0);
    }
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray pdf = file.readAll();
    QVERIFY(pdf.contains("/Width 1600") && pdf.contains("/Height 1000"));
    QVERIFY(pdf.contains("/Width 640"));
}

void TestPrintGroups::remotePicturesAreNotLoaded()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    const QString address = QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort());
    const QString text = QStringLiteral("![One](%1one.png)\n\n![Two](a.png)\n\n![Three](%1three.png)\n\n").arg(address);
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource source(text, options());
    source.paginate(content);
    shoot(source, content, QStringLiteral("page-remote"));
    paint(source, 0, content);
    QTest::qWait(100);
    QVERIFY(!server.hasPendingConnections());
    QVERIFY(source.downloading().isEmpty());
    QCOMPARE(source.groups().size(), 1);
    // Each has its place, those not loaded an empty one with its text.
    for (const Item &item : source.items())
        QVERIFY(item.page == 0 && !item.rect.isEmpty());
}

void TestPrintGroups::aHundredPictures()
{
    QString text = QStringLiteral("# Many\n\n") + paragraph(1);
    for (int i = 0; i < 100; ++i)
        text += QStringLiteral("![Picture %1](%2.png)\n\n").arg(i).arg("abcdef"[i % 6]);
    const QSizeF content = pageOf().contentRect().size();
    MarkdownSource source(text, options(pageOf(), 2));
    QElapsedTimer timer;
    timer.start();
    source.paginate(content);
    const qint64 laidOut = timer.elapsed();
    QCOMPARE(source.groups().constFirst().shown.size(), 100);
    QCOMPARE(source.items().at(26).letter, QStringLiteral("aa"));
    int last = 0;
    for (const int i : source.groups().constFirst().shown) {
        QVERIFY(source.items().at(i).page >= last);
        last = source.items().at(i).page;
    }
    timer.restart();
    (void)source.groupSketch(0, 1, source.options());
    qInfo("100 pictures: laid out in %lld ms (%d pages), a sketch in %lld ms", laidOut, source.pageCount(), timer.elapsed());
    for (int p = 0; p < source.pageCount(); ++p)
        paint(source, p, content, 0.5);
    QVERIFY(laidOut < 10000);
}

// The window -------------------------------------------------------------------

void TestPrintGroups::cleanup()
{
    // (Each test starts with the app's own choices.)
    PrintSettings::builtInDefaults(true).remember(true);
}

std::unique_ptr<PrintDialog> TestPrintGroups::open(const QString &text, bool figures, const QString &path) const
{
    PrintDocument document;
    document.text = text;
    document.markdown = true;
    document.baseDirectory = m_dir.path();
    document.info.name = QStringLiteral("notes.md");
    document.info.path = path;
    auto dialog = std::make_unique<PrintDialog>(document);
    PrintSettings s = dialog->settings();
    s.paper = QStringLiteral("Letter");
    dialog->applySettings(s);
    dialog->endStep();
    dialog->resize(1180, 860);
    if (figures)
        dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"))->setCurrentIndex(1);
    dialog->show();
    (void)QTest::qWaitForWindowExposed(dialog.get());
    settle(dialog.get());
    return dialog;
}

void TestPrintGroups::settle(PrintDialog *dialog)
{
    QTRY_VERIFY(dialog->source().isComplete());
    QTest::qWait(1);
    dialog->previewWidget()->grab(); // (Drawn: the sketch is made of it.)
}

void TestPrintGroups::cardsReady(PrintDialog *dialog)
{
    QTRY_VERIFY_WITH_TIMEOUT(dialog->setCardsReady(), 20000);
}

QPoint TestPrintGroups::at(PrintDialog *dialog, const QPointF &content)
{
    const QPointF paper = content + dialog->pageSetup().contentRect().topLeft();
    return page(dialog)->toWidget(QRectF(paper, QSizeF())).topLeft().toPoint();
}

void TestPrintGroups::drag(PrintDialog *dialog, const QPointF &from, const QPointF &to, bool release)
{
    QWidget *preview = dialog->previewWidget();
    const QPoint a = at(dialog, from);
    const QPoint b = at(dialog, to);
    QTest::mouseMove(preview, a);
    QTest::mousePress(preview, Qt::LeftButton, {}, a);
    settle(dialog);
    for (int i = 1; i <= 6; ++i)
        QTest::mouseMove(preview, a + (b - a) * i / 6);
    if (release) {
        QTest::mouseRelease(preview, Qt::LeftButton, {}, b);
        settle(dialog);
    }
}

// The list: "Group of 2 pictures|p. 1|2 per row", "  (a)  a.png|p. 1|row 1", ...
QStringList TestPrintGroups::rows(PrintDialog *dialog)
{
    QStringList list;
    auto *tree = dialog->findChild<QTreeWidget *>(QStringLiteral("PrintItems"));
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        list.append(((*it)->parent() ? QStringLiteral("  ") : QString()) + (*it)->text(0) + u'|' + (*it)->text(1) + u'|' + (*it)->text(2));
    return list;
}

void TestPrintGroups::shoot(QWidget *widget, const QString &name) const
{
    if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty()) {
        QTest::qWait(60); // (Rows hidden or shown just now: laid out.)
        QVERIFY(widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
    }
}

void TestPrintGroups::setCards()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2), false);
    const auto cards = [&] {
        QList<PrintSetCard *> list;
        for (const char *name : {"setLargePictures", "setBalanced", "setSavePaper"})
            list.append(static_cast<PrintSetCard *>(dialog->findChild<QAbstractButton *>(QLatin1String(name))));
        return list;
    }();
    QVERIFY(cards.at(0) && cards.at(1) && cards.at(2));
    QVERIFY(cards.at(0)->isVisible());
    QVERIFY(cards.at(0)->isChecked() && !cards.at(1)->isChecked() && !cards.at(2)->isChecked());
    cardsReady(dialog.get());
    QCOMPARE(cards.at(0)->countText(), QStringLiteral("%1 pages").arg(dialog->source().pageCount()));
    QCOMPARE(cards.at(0)->pages().size(), qMin(4, dialog->source().pageCount()));
    QCOMPARE(cards.at(2)->countText(), QStringLiteral("1 page"));
    // Choosing one sets the choices below it, as one step.
    auto *together = dialog->findChild<QComboBox *>(QStringLiteral("picturesTogether"));
    auto *columns = dialog->findChild<QComboBox *>(QStringLiteral("columns"));
    auto *margins = dialog->findChild<QComboBox *>(QStringLiteral("margins"));
    const QString before = cards.at(0)->countText();
    cards.at(2)->click();
    settle(dialog.get());
    QCOMPARE(together->currentText(), QStringLiteral("Side by side"));
    QCOMPARE(columns->currentData().toInt(), 2);
    QCOMPARE(margins->currentData().toString(), QStringLiteral("narrow"));
    QCOMPARE(dialog->source().pageCount(), 1);
    QVERIFY(cards.at(2)->isChecked() && !cards.at(0)->isChecked());
    // They show the same as before: nothing else changed.
    QVERIFY(dialog->setCardsReady());
    QCOMPARE(cards.at(0)->countText(), before);
    // Clicked again it stays chosen, and that is no step.
    cards.at(2)->click();
    QVERIFY(cards.at(2)->isChecked());
    dialog->undo();
    settle(dialog.get());
    QVERIFY(cards.at(0)->isChecked() && !cards.at(2)->isChecked());
    QVERIFY(!dialog->canUndo() || !cards.at(2)->isChecked());
    // A choice below changed: none is marked, or the one it now matches.
    columns->setCurrentIndex(columns->findData(2));
    for (const PrintSetCard *card : cards)
        QVERIFY(!card->isChecked());
    columns->setCurrentIndex(columns->findData(1));
    together->setCurrentIndex(1);
    QVERIFY(cards.at(1)->isChecked());
    // Another paper: the cards are made again.
    QVERIFY(dialog->setCardsReady());
    dialog->findChild<QComboBox *>(QStringLiteral("orientation"))->setCurrentIndex(1);
    settle(dialog.get());
    QVERIFY(!dialog->setCardsReady());
    cardsReady(dialog.get());
}

void TestPrintGroups::setsAreNotShownWithoutGroups()
{
    const auto dialog = open(paragraph(1) + QStringLiteral("![One](a.png)\n\n") + paragraph(2), false);
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("setsSection"))->isVisible());
    QVERIFY(!dialog->findChild<QComboBox *>(QStringLiteral("picturesTogether"))->isVisible());
}

void TestPrintGroups::windowOpensBeforeTheCards()
{
    QString text = QStringLiteral("# Long\n\n") + m_four;
    for (int i = 0; i < 1500; ++i)
        text += paragraph(i);
    PrintDocument document;
    document.text = text;
    document.markdown = true;
    document.baseDirectory = m_dir.path();
    QElapsedTimer timer;
    timer.start();
    PrintDialog dialog(document);
    dialog.resize(1180, 860);
    dialog.show();
    dialog.previewWidget()->grab();
    const qint64 opened = timer.elapsed();
    QVERIFY(!dialog.setCardsReady());
    // Then in short steps, the window answering between them.
    qint64 longest = 0;
    QElapsedTimer all;
    all.start();
    while (!dialog.setCardsReady() && all.elapsed() < 60000) {
        QElapsedTimer step;
        step.start();
        QCoreApplication::processEvents();
        longest = qMax(longest, step.elapsed());
    }
    QVERIFY(dialog.setCardsReady());
    qInfo("%d pages: shown after %lld ms, the cards %lld ms later, the longest step %lld ms", dialog.source().pageCount(), opened,
          all.elapsed(), longest);
}

void TestPrintGroups::listOfAGroup()
{
    const auto dialog = open(QStringLiteral("![Alone](b.png)\n\n") + paragraph(1) + m_four + paragraph(2) + QStringLiteral("| a | b |\n|--|--|\n| 1 | 2 |\n"));
    QStringList list = rows(dialog.get());
    QCOMPARE(list.size(), 7);
    QVERIFY(list.at(0).startsWith(QStringLiteral("Picture  b.png|p. 1|")));
    QVERIFY(list.at(1).startsWith(QStringLiteral("Group of 4 pictures|p. ")) && list.at(1).endsWith(QStringLiteral("|full size")));
    QVERIFY(list.at(2).startsWith(QStringLiteral("  Picture  a.png|")));
    QVERIFY(list.at(6).startsWith(QStringLiteral("Table  a|")));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::LargeEnough;
    s.numberFigures = true;
    dialog->applySettings(s);
    settle(dialog.get());
    list = rows(dialog.get());
    QVERIFY(list.at(0).startsWith(QStringLiteral("Figure 1  b.png|")));
    QVERIFY(list.at(1).startsWith(QStringLiteral("Figure 2  4 pictures|")) && list.at(1).endsWith(QStringLiteral("|2 per row")));
    QVERIFY(list.at(2).startsWith(QStringLiteral("  (a)  a.png|")) && list.at(2).endsWith(QStringLiteral("|row 1")));
    QVERIFY(list.at(5).startsWith(QStringLiteral("  (d)  f.png|")) && list.at(5).endsWith(QStringLiteral("|row 2")));
    // Taken out: under it still, after the others.
    ItemChoices out = dialog->itemChoices(dialog->items().at(1).id);
    out.outOfGroup = true;
    dialog->setItemChoices(out);
    settle(dialog.get());
    list = rows(dialog.get());
    QVERIFY(list.at(2).startsWith(QStringLiteral("  (a)  d.png|")));
    QVERIFY(list.at(5).startsWith(QStringLiteral("  Figure 2  a.png|")) && list.at(5).endsWith(QStringLiteral("|on its own")));
}

void TestPrintGroups::groupChoices()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2));
    const QString id = dialog->groups().constFirst().id;
    dialog->selectItem(id);
    QCOMPARE(dialog->selectedItem(), id);
    const auto combo = [&](const char *name) { return dialog->findChild<QComboBox *>(QLatin1String(name)); };
    const auto toggle = [&](const char *name) { return dialog->findChild<QAbstractButton *>(QLatin1String(name)); };
    QVERIFY(combo("groupLayout")->isVisible());
    QVERIFY(!combo("groupPerRow")->isVisible()); // Full size: nothing to choose
    QVERIFY(!combo("itemWhere")->isVisible());
    combo("groupLayout")->setCurrentIndex(2);
    settle(dialog.get());
    QVERIFY(dialog->groups().constFirst().sideBySide);
    QCOMPARE(dialog->settings().picturesTogether, PicturesOnPaper::FullSize); // For this one alone
    QVERIFY(combo("groupPerRow")->isVisible() && combo("itemWhere")->isVisible() && !combo("itemAround")->isVisible());
    QCOMPARE(combo("groupPerRow")->currentText(), QStringLiteral("Automatic (%1)").arg(dialog->groups().constFirst().mostPerRow));
    combo("groupPerRow")->setCurrentIndex(2);
    QCOMPARE(dialog->groups().constFirst().mostPerRow, 2);
    toggle("groupSameHeight")->click();
    combo("groupSpace")->setCurrentIndex(2);
    toggle("groupLetters")->click();
    combo("itemWidth")->setCurrentIndex(combo("itemWidth")->findData(75));
    combo("itemAlign")->setCurrentIndex(1);
    combo("itemWhere")->setCurrentIndex(1);
    auto *caption = dialog->findChild<QLineEdit *>(QStringLiteral("itemCaption"));
    caption->setFocus();
    caption->setText(QStringLiteral("All the runs"));
    dialog->previewWidget()->setFocus(); // (Left: that is when it counts.)
    settle(dialog.get());
    const ItemChoices c = dialog->itemChoices(id);
    QVERIFY(c.together == PicturesOnPaper::SideBySide && c.perRow == 2 && !c.sameHeight && c.space == GroupSpace::Wide && !c.letters);
    QVERIFY(c.width == FigureWidth::Percent && c.widthPercent == 75 && c.align == ItemAlign::Centre && c.where == FigurePlace::Top);
    QCOMPARE(c.caption, std::optional<QString>(QStringLiteral("All the runs")));
    const Group group = dialog->groups().constFirst();
    QCOMPARE(group.widthPercent, 75);
    QCOMPARE(group.align, ItemAlign::Centre);
    QCOMPARE(group.caption, QStringLiteral("All the runs"));
    // Its outline is around all of it.
    const std::optional<QRectF> outline = dialog->itemOutline();
    QVERIFY(outline);
    QVERIFY(qAbs(outline->width() - group.parts.constFirst().rect.width()) < 1);
    // The same as for all is no choice of its own.
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::SideBySide;
    dialog->applySettings(s);
    combo("groupLayout")->setCurrentIndex(0);
    combo("groupLayout")->setCurrentIndex(2);
    QVERIFY(!dialog->itemChoices(id).together);
}

void TestPrintGroups::pictureChoices()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::SideBySide;
    dialog->applySettings(s);
    settle(dialog.get());
    const QString id = dialog->items().at(1).id;
    dialog->selectItem(id);
    auto *place = dialog->findChild<QComboBox *>(QStringLiteral("picturePlace"));
    auto *in = dialog->findChild<QAbstractButton *>(QStringLiteral("pictureInGroup"));
    auto *width = dialog->findChild<QComboBox *>(QStringLiteral("itemWidth"));
    QVERIFY(place->isVisible() && in->isVisible() && width->isVisible());
    QVERIFY(!dialog->findChild<QComboBox *>(QStringLiteral("itemWhere"))->isVisible());
    QCOMPARE(place->count(), 4);
    QCOMPARE(place->currentText(), QStringLiteral("2 (b)"));
    place->setCurrentIndex(3);
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 2, 3, 1}));
    QCOMPARE(dialog->selectedItem(), id);
    QCOMPARE(dialog->items().at(1).letter, QStringLiteral("d"));
    width->setCurrentIndex(width->findData(40));
    settle(dialog.get());
    QCOMPARE(dialog->items().at(1).widthPercent, 40);
    in->click();
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 2, 3}));
    QVERIFY(!place->isVisible() && !in->isChecked());
    QVERIFY(dialog->findChild<QComboBox *>(QStringLiteral("itemWhere"))->isVisible());
    QCOMPARE(dialog->itemChoices(id).width, FigureWidth::Automatic);
    in->click(); // Back, where it was.
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 2, 3, 1}));
}

void TestPrintGroups::resetGroup()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::LargeEnough;
    dialog->applySettings(s);
    settle(dialog.get());
    const QString id = dialog->groups().constFirst().id;
    const QList<int> shown = dialog->groups().constFirst().shown;
    dialog->selectItem(id);
    auto *reset = dialog->findChild<QPushButton *>(QStringLiteral("resetGroup"));
    QVERIFY(reset->isVisible() && !reset->isEnabled());
    ItemChoices c = dialog->itemChoices(id);
    c.perRow = 1;
    c.caption = QStringLiteral("Kept");
    c.order = {dialog->items().at(3).id, dialog->items().at(0).id};
    ItemChoices out = dialog->itemChoices(dialog->items().at(2).id);
    out.outOfGroup = true;
    ItemChoices wide = dialog->itemChoices(dialog->items().at(0).id);
    wide.width = FigureWidth::Percent;
    dialog->setItemsChoices({c, out, wide});
    settle(dialog.get());
    QVERIFY(reset->isEnabled());
    reset->click();
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, shown);
    QCOMPARE(dialog->groups().constFirst().mostPerRow, 2);
    QCOMPARE(dialog->groups().constFirst().caption, QStringLiteral("Kept"));
    QVERIFY(!reset->isEnabled());
    QCOMPARE(dialog->settings().picturesTogether, PicturesOnPaper::LargeEnough); // The set chosen
    dialog->undo(); // One step.
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown.size(), 3);
    QCOMPARE(dialog->itemChoices(id).perRow, 1);
    // Restore all defaults: this too, and can be undone.
    dialog->findChild<QPushButton *>(QStringLiteral("restoreDefaults"))->click();
    settle(dialog.get());
    QVERIFY(!dialog->groups().constFirst().sideBySide);
    QVERIFY(dialog->itemChoices(id).isDefault());
    dialog->undo();
    settle(dialog.get());
    QCOMPARE(dialog->itemChoices(id).perRow, 1);
}

void TestPrintGroups::undoShowsTheGroup()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2) + QStringLiteral("![Other](b.png)\n\n"));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::SideBySide;
    dialog->applySettings(s);
    dialog->endStep();
    settle(dialog.get());
    const Item first = dialog->items().at(0);
    drag(dialog.get(), QPointF(dialog->items().at(1).rect.left() - 5, first.rect.center().y()),
         QPointF(dialog->items().at(1).rect.left() + 25, first.rect.center().y()));
    QVERIFY(dialog->items().at(0).widthPercent > first.widthPercent);
    dialog->selectItem(dialog->items().at(4).id);
    dialog->undo();
    settle(dialog.get());
    QCOMPARE(dialog->selectedItem(), dialog->groups().constFirst().id);
    QCOMPARE(dialog->items().at(0).widthPercent, first.widthPercent);
    dialog->redo();
    settle(dialog.get());
    QVERIFY(dialog->items().at(0).widthPercent > first.widthPercent);
}

void TestPrintGroups::clickChooses()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2), false);
    auto *tabs = dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"));
    const Item first = dialog->items().at(0);
    QCOMPARE(dialog->previewPage(), first.page);
    // On the text: nothing.
    QTest::mouseClick(dialog->previewWidget(), Qt::LeftButton, {}, at(dialog.get(), QPointF(50, 5)));
    QCOMPARE(tabs->currentIndex(), 0);
    QTest::mouseClick(dialog->previewWidget(), Qt::LeftButton, {}, at(dialog.get(), first.rect.center()));
    QCOMPARE(tabs->currentIndex(), 1);
    QCOMPARE(dialog->selectedItem(), first.id);
    QVERIFY(!dialog->canUndo() || dialog->settings().items.isEmpty());
}

void TestPrintGroups::dragAGap()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::LargeEnough;
    dialog->applySettings(s);
    dialog->endStep();
    settle(dialog.get());
    const Item a = dialog->items().at(0);
    const Item b = dialog->items().at(1);
    QCOMPARE(a.groupRow, b.groupRow);
    const QPointF gap((a.rect.right() + b.rect.left()) / 2, a.rect.center().y());
    drag(dialog.get(), gap, gap + QPointF(60, 0));
    const Item a2 = dialog->items().at(0);
    const Item b2 = dialog->items().at(1);
    QVERIFY2(qAbs(a2.rect.width() - a.rect.width() - 60) < 5, qPrintable(QString::number(a2.rect.width() - a.rect.width())));
    QVERIFY(qAbs(b.rect.width() - b2.rect.width() - 60) < 5);
    QVERIFY(qAbs(b2.rect.right() - b.rect.right()) < 3); // The row stays full.
    QCOMPARE(dialog->items().at(2).widthPercent, dialog->items().at(3).widthPercent); // The other row as it was.
    // The same choices as the list's.
    QCOMPARE(dialog->itemChoices(a.id).width, FigureWidth::Percent);
    QCOMPARE(dialog->itemChoices(a.id).widthPercent, a2.widthPercent);
    // Not further than leaves the other a tenth of the row.
    drag(dialog.get(), QPointF((a2.rect.right() + b2.rect.left()) / 2, a2.rect.bottom() - 5), QPointF(460, a2.rect.bottom() - 5));
    QCOMPARE(dialog->items().at(1).widthPercent, 10);
    dialog->undo();
    dialog->undo(); // Each drag a step.
    settle(dialog.get());
    QCOMPARE(dialog->items().at(0).rect, a.rect);
}

void TestPrintGroups::dragOntoAnother()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::LargeEnough;
    dialog->applySettings(s);
    dialog->endStep();
    settle(dialog.get());
    const QRectF last = dialog->items().at(3).rect;
    drag(dialog.get(), dialog->items().at(0).rect.center(), last.center());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{1, 2, 3, 0}));
    QCOMPARE(dialog->items().at(0).letter, QStringLiteral("d"));
    QCOMPARE(dialog->selectedItem(), dialog->items().at(0).id);
    // Dropped on itself: nothing.
    const QJsonArray before = dialog->settings().items;
    drag(dialog.get(), dialog->items().at(0).rect.center(), dialog->items().at(0).rect.center() + QPointF(20, 10));
    QCOMPARE(dialog->settings().items, before);
    dialog->undo();
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 1, 2, 3}));
}

void TestPrintGroups::dragOutAndBack()
{
    const auto dialog = open(m_four + paragraph(1));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::SideBySide;
    dialog->applySettings(s);
    dialog->endStep();
    settle(dialog.get());
    const Group group = dialog->groups().constFirst();
    drag(dialog.get(), dialog->items().at(1).rect.center(), QPointF(200, group.parts.constFirst().rect.bottom() + 80));
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 2, 3}));
    const Item out = dialog->items().at(1);
    QVERIFY(out.placeInGroup < 0 && out.page == 0 && out.rect.width() > 300);
    // Back onto the last: it takes that place.
    drag(dialog.get(), out.rect.center(), dialog->items().at(3).rect.center());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 2, 1, 3}));
    dialog->undo();
    dialog->undo();
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 1, 2, 3}));
}

void TestPrintGroups::dragASide()
{
    const auto dialog = open(paragraph(1) + QStringLiteral("![Alone](a.png)\n\n") + paragraph(2));
    const Item before = dialog->items().at(0);
    QCOMPARE(before.widthPercent, 100);
    const QPointF side(before.rect.right(), before.rect.center().y());
    drag(dialog.get(), side, side - QPointF(before.rect.width() * 0.3, 0));
    const Item after = dialog->items().at(0);
    QVERIFY2(qAbs(after.widthPercent - 70) <= 1, qPrintable(QString::number(after.widthPercent)));
    QCOMPARE(dialog->itemChoices(before.id).widthPercent, after.widthPercent);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("itemWidth"))->currentData().toInt(), after.widthPercent);
    // Pulled all the way out: the full line.
    const QPointF now(after.rect.right(), after.rect.center().y());
    drag(dialog.get(), now, now + QPointF(200, 0));
    QCOMPARE(dialog->itemChoices(before.id).width, FigureWidth::Full);
    dialog->undo();
    dialog->undo();
    QCOMPARE(dialog->itemChoices(before.id).width, FigureWidth::Automatic);
}

void TestPrintGroups::dragToTopAndBottom()
{
    const auto dialog = open(paragraph(1) + QStringLiteral("![Alone](c.png)\n\n") + paragraph(2));
    const QString id = dialog->items().at(0).id;
    const qreal height = dialog->pageSetup().contentRect().height();
    drag(dialog.get(), dialog->items().at(0).rect.center(), QPointF(200, height - 20));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::Bottom);
    drag(dialog.get(), dialog->items().at(0).rect.center(), QPointF(200, 15));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::Top);
    QVERIFY(dialog->items().at(0).rect.top() < 12);
    drag(dialog.get(), dialog->items().at(0).rect.center(), QPointF(200, height / 2));
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::InText);
    dialog->undo();
    QCOMPARE(dialog->itemChoices(id).where, FigurePlace::Top);
}

void TestPrintGroups::theResultIsShownWhileDragging()
{
    // A short document: the page as it will be, the text below too. A long
    // one: a sketch of the group, quickly.
    for (const bool longer : {false, true}) {
        QString text = paragraph(1) + m_four + paragraph(2);
        for (int i = 0; longer && i < 700; ++i)
            text += paragraph(i);
        const auto dialog = open(text);
        PrintSettings s = dialog->settings();
        s.picturesTogether = PicturesOnPaper::LargeEnough;
        dialog->applySettings(s);
        dialog->endStep();
        settle(dialog.get());
        QVERIFY((dialog->source().pageCount() > 40) == longer);
        QWidget *preview = dialog->previewWidget();
        const QImage before = preview->grab().toImage();
        const Item a = dialog->items().at(0);
        const Item b = dialog->items().at(1);
        const QPointF gap((a.rect.right() + b.rect.left()) / 2, a.rect.center().y());
        drag(dialog.get(), gap, gap + QPointF(70, 0), false);
        QElapsedTimer timer;
        timer.start();
        QTest::mouseMove(preview, at(dialog.get(), gap + QPointF(72, 0)));
        const QImage during = preview->grab().toImage();
        qInfo("%d pages: a move of the pointer took %lld ms", dialog->source().pageCount(), timer.elapsed());
        QVERIFY(during != before);
        QVERIFY(!dialog->itemChoices(a.id).widthPercent || dialog->itemChoices(a.id).width == FigureWidth::Automatic); // Not yet
        QTest::mouseRelease(preview, Qt::LeftButton, {}, at(dialog.get(), gap + QPointF(72, 0)));
        settle(dialog.get());
        const QImage after = preview->grab().toImage();
        // Under the group, where only the text is.
        const qreal bottom = dialog->groups().constFirst().parts.constFirst().rect.bottom() + 12;
        const QRect below(at(dialog.get(), QPointF(0, bottom)), at(dialog.get(), QPointF(468, 640)));
        QVERIFY(after.copy(below) != before.copy(below));
        QCOMPARE(during.copy(below) == after.copy(below), !longer);
    }
}

void TestPrintGroups::escapeCancels()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::SideBySide;
    dialog->applySettings(s);
    dialog->endStep();
    settle(dialog.get());
    const QJsonArray before = dialog->settings().items;
    const QImage page = dialog->previewWidget()->grab().toImage();
    drag(dialog.get(), dialog->items().at(0).rect.center(), dialog->items().at(3).rect.center(), false);
    QVERIFY(dialog->previewWidget()->grab().toImage() != page); // The sketch.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QVERIFY(dialog->isVisible()); // (The window stays.)
    QTest::mouseMove(dialog->previewWidget(), at(dialog.get(), dialog->items().at(2).rect.center()));
    QTest::mouseRelease(dialog->previewWidget(), Qt::LeftButton, {}, at(dialog.get(), dialog->items().at(3).rect.center()));
    settle(dialog.get());
    QCOMPARE(dialog->settings().items, before);
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 1, 2, 3}));
    dialog->undo(); // The step before: the choice for all.
    QCOMPARE(dialog->settings().picturesTogether, PicturesOnPaper::FullSize);
}

void TestPrintGroups::pointerShowsWhatCanBeDragged()
{
    const auto dialog = open(paragraph(1, 20) + QStringLiteral("![A](a.png)\n\n![B](d.png)\n\n") + paragraph(2, 20) + QStringLiteral("<img src=\"c.png\" width=\"150\">\n\n| a |\n|--|\n| 1 |\n"));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::SideBySide;
    dialog->applySettings(s);
    settle(dialog.get());
    QWidget *preview = dialog->previewWidget();
    const auto over = [&](const QPointF &content) {
        QTest::mouseMove(preview, at(dialog.get(), content));
        return preview->cursor().shape();
    };
    const QList<Item> items = dialog->items();
    QCOMPARE(over(items.at(0).rect.center()), Qt::OpenHandCursor);
    QCOMPARE(over(QPointF((items.at(0).rect.right() + items.at(1).rect.left()) / 2, items.at(0).rect.center().y())), Qt::SplitHCursor);
    QCOMPARE(over(QPointF(items.at(2).rect.right(), items.at(2).rect.center().y())), Qt::SizeHorCursor);
    QCOMPARE(over(items.at(2).rect.center()), Qt::OpenHandCursor);
    QCOMPARE(over(items.at(3).rect.center()), Qt::PointingHandCursor); // A table: a click chooses it.
    QCOMPARE(over(QPointF(10, 5)), Qt::ArrowCursor);
}

void TestPrintGroups::keysOnThePage()
{
    const auto dialog = open(paragraph(1) + m_four + paragraph(2) + QStringLiteral("![Alone](c.png)\n\n"));
    PrintSettings s = dialog->settings();
    s.picturesTogether = PicturesOnPaper::LargeEnough;
    dialog->applySettings(s);
    dialog->endStep();
    settle(dialog.get());
    QWidget *preview = dialog->previewWidget();
    dialog->selectItem(dialog->items().at(0).id);
    preview->setFocus();
    const int before = dialog->items().at(0).widthPercent;
    // Held down: one step.
    for (int i = 0; i < 5; ++i)
        QTest::keyPress(preview, Qt::Key_Right);
    QTest::keyRelease(preview, Qt::Key_Right);
    settle(dialog.get());
    QVERIFY(qAbs(dialog->items().at(0).widthPercent - before - 5) <= 1);
    QTest::keyClick(preview, Qt::Key_Right, Qt::AltModifier);
    settle(dialog.get());
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{1, 0, 2, 3}));
    dialog->undo();
    QCOMPARE(dialog->groups().constFirst().shown, (QList<int>{0, 1, 2, 3}));
    dialog->undo();
    QCOMPARE(dialog->items().at(0).widthPercent, before);
    // A picture alone.
    dialog->selectItem(dialog->items().at(4).id);
    settle(dialog.get());
    const int alone = dialog->items().at(4).widthPercent;
    QTest::keyClick(preview, Qt::Key_Left);
    settle(dialog.get());
    QCOMPARE(dialog->itemChoices(dialog->items().at(4).id).widthPercent, alone - 1);
}

void TestPrintGroups::theDocumentStaysAsItIs()
{
    const QString text = paragraph(1) + m_four + paragraph(2);
    const QString path = m_dir.filePath(QStringLiteral("kept.md"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(text.toUtf8());
    }
    QJsonArray items;
    {
        const auto dialog = open(text, true, path);
        PrintSettings s = dialog->settings();
        s.picturesTogether = PicturesOnPaper::LargeEnough;
        dialog->applySettings(s);
        settle(dialog.get());
        drag(dialog.get(), dialog->items().at(0).rect.center(), dialog->items().at(3).rect.center());
        const QRectF first = dialog->items().at(1).rect;
        const QPointF gap(dialog->items().at(2).rect.left() - 5, first.center().y());
        drag(dialog.get(), gap, gap + QPointF(40, 0));
        items = dialog->settings().items;
        QVERIFY(!items.isEmpty());
        QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("kept.pdf"))));
    }
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), text);
    // The next print starts with them.
    const auto again = open(text, true, path);
    QCOMPARE(again->settings().items, items);
    QCOMPARE(again->groups().constFirst().shown, (QList<int>{1, 2, 3, 0}));
}

void TestPrintGroups::screenshots()
{
    if (qEnvironmentVariable("VN_SCREENSHOT_DIR").isEmpty())
        QSKIP("VN_SCREENSHOT_DIR is not set");
    const QString text = QStringLiteral("# Watching a small satellite\n\n") + paragraph(1, 40)
                         + QStringLiteral("![The antenna on the hill](a.png)\n\n![A pass at night](b.png)\n\n![First picture of the ground](wide.png)\n\n"
                                          "![Contacts per day](c.png)\n\n")
                         + paragraph(2) + QStringLiteral("## What we learned\n\n") + paragraph(3) + QStringLiteral("![The team](d.png)\n\n") + paragraph(4);
    const QList<theme::ThemeInfo> themes = theme::themes();
    for (const QString &theme : {themes.constFirst().id, themes.constLast().id}) {
        const QString suffix = theme == themes.constFirst().id ? QString() : u'-' + theme;
        Settings::instance().setValue(key::theme, theme);
        theme::apply(*qApp);
        const auto dialog = open(text, false);
        cardsReady(dialog.get());
        dialog->findChild<QAbstractButton *>(QStringLiteral("setBalanced"))->click();
        settle(dialog.get());
        cardsReady(dialog.get());
        shoot(dialog.get(), QStringLiteral("window-sets") + suffix);
        auto *together = dialog->findChild<QComboBox *>(QStringLiteral("picturesTogether"));
        for (QWidget *w = together; w; w = w->parentWidget()) {
            if (auto *area = qobject_cast<QScrollArea *>(w))
                area->ensureWidgetVisible(together, 0, 120);
        }
        shoot(dialog.get(), QStringLiteral("window-choice-for-all") + suffix);
        auto *tabs = dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"));
        tabs->setCurrentIndex(1);
        dialog->selectItem(dialog->groups().constFirst().id);
        settle(dialog.get());
        shoot(dialog.get(), QStringLiteral("window-group") + suffix);
        const QPointF gap(dialog->items().at(1).rect.left() - 5, dialog->items().at(1).rect.center().y());
        drag(dialog.get(), gap, gap + QPointF(60, 0), false);
        shoot(dialog.get(), QStringLiteral("window-drag-gap") + suffix);
        QTest::keyClick(dialog->previewWidget(), Qt::Key_Escape);
        QTest::mouseRelease(dialog->previewWidget(), Qt::LeftButton);
        drag(dialog.get(), dialog->items().at(0).rect.center(), dialog->items().at(3).rect.center(), false);
        shoot(dialog.get(), QStringLiteral("window-drag-onto") + suffix);
        QTest::keyClick(dialog->previewWidget(), Qt::Key_Escape);
        QTest::mouseRelease(dialog->previewWidget(), Qt::LeftButton);
        drag(dialog.get(), dialog->items().at(0).rect.center(), QPointF(230, dialog->groups().constFirst().parts.constFirst().rect.bottom() + 90), false);
        shoot(dialog.get(), QStringLiteral("window-drag-out") + suffix);
        QTest::mouseRelease(dialog->previewWidget(), Qt::LeftButton, {},
                            at(dialog.get(), QPointF(230, dialog->groups().constFirst().parts.constFirst().rect.bottom() + 90)));
        settle(dialog.get());
        shoot(dialog.get(), QStringLiteral("window-picture-out") + suffix);
        dialog->undo();
        dialog->selectItem(dialog->items().at(2).id);
        settle(dialog.get());
        shoot(dialog.get(), QStringLiteral("window-picture-in-group") + suffix);
    }
    Settings::instance().setValue(key::theme, themes.constFirst().id);
    theme::apply(*qApp);
}

QTEST_MAIN(TestPrintGroups)
#include "test_print_groups.moc"
