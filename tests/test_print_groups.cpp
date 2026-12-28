// Printing pictures that stand together: their rows on the page ("Pictures
// that stand together" in the Print window, and each group's own choices),
// their letters, numbers and mentions, pictures taken out of a group, the
// ready-made sets, and dragging them on the page. Set VN_SCREENSHOT_DIR to
// also save pages and the window.
#include "Settings.h"
#include "Theme.h"
#include "markdown/PictureLayout.h"
#include "print/MarkdownPrint.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QPdfWriter>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>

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
    void settingsRoundTrip();
    void sets();
    void sketchIsWhereTheyGo();
    void fullResolutionInPdf();
    void remotePicturesAreNotLoaded();
    void aHundredPictures();

private:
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
    // "a.png", ...: 640 x 480 but b (900 x 400), c (300 x 500) and wide (1600 x 1000).
    QTemporaryDir m_dir;
    const QString m_four = QStringLiteral("![First](a.png)\n\n![Second](d.png)\n\n![Third](e.png)\n\n![Fourth](f.png)\n\n");
};

void TestPrintGroups::initTestCase()
{
    QVERIFY(m_dir.isValid());
    const QDir dir(m_dir.path());
    makeChart(dir.filePath(QStringLiteral("a.png")), 640, 480, 210);
    makeChart(dir.filePath(QStringLiteral("b.png")), 900, 400, 30);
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
        for (int columns = 1; columns <= 3; ++columns) {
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

QTEST_MAIN(TestPrintGroups)
#include "test_print_groups.moc"
