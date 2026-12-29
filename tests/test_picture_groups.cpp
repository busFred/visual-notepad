// Pictures that stand together (figures::pictureGroups): which they are, how
// they are laid out, what the user chooses for a group and where that is
// kept, editing among them, columns, and the picture shown large while the
// pointer rests on one.
#include "DocumentTab.h"
#include "MainWindow.h"
#include "PreferencesDialog.h"
#include "Session.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "layouts/ReadingLayouts.h"
#include "markdown/FigureIndex.h"
#include "markdown/ImageViewer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/PictureLayout.h"
#include "markdown/VisualView.h"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLinearGradient>
#include <QDropEvent>
#include <QMimeData>
#include <QUrl>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>

#include <cstdlib>
#include <memory>

using namespace vn;
using together::Options;

namespace {

const QString quitWhileReading = QStringLiteral("--quit-while-reading");

struct ProbeView : VisualView
{
    using VisualView::VisualView;
    using VisualView::row;
    using VisualView::rowCount;
    using VisualView::rowOfLine;
    using VisualView::textWidth;
    bool boundsOfLine(int line, qreal *top, qreal *bottom) { return lineBounds(line, top, bottom); }
    qreal textMargin() const { return textLeft(); }
    std::pair<int, int> rowLines(int line) const
    {
        const Row r = row(rowOfLine(line));
        return {r.firstLine, r.lastLine};
    }
};

rust::Vec<core::Block> parse(const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    core::RenderOptions options{};
    options.math = true;
    return core::blocks(rust::Str(utf8.constData(), utf8.size()), options);
}

// "2,3": a group of two pictures, then one of three.
QString groupsOf(const QString &text)
{
    const rust::Vec<core::Block> blocks = parse(text);
    QStringList sizes;
    for (const figures::PictureGroup &group : figures::pictureGroups({blocks.data(), blocks.size()}))
        sizes << QString::number(group.pictures.size());
    return sizes.join(u',');
}

QString nameOf(PicturesTogether together)
{
    return togetherName(together);
}

} // namespace

class TestPictureGroups : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void whichPicturesStandTogether_data();
    void whichPicturesStandTogether();
    void descriptionsAndPlaces();
    void rowsOfOneHeight_data();
    void rowsOfOneHeight();
    void aRowIsSizedInSteps();
    void equalTilesFillTheRow();
    void oneLargeKeepsItsRoom();

    void paragraphsOfPicturesAreOneRow();
    void linesOfOneParagraph();
    void badgesAndWordsStayAsTheyAre();
    void eachWayAsChosenInPreferences();
    void preferencesHaveBothSettings();
    void theMenuChoosesForOneGroup();
    void theMenuIsForGroupsOnly();
    void aChoiceStaysThroughEdits();
    void choicesComeBackInEachView();
    void olderFilesAndUnknownWays();
    void theBarSizesTheGroup();
    void aClickShowsTheSmallOneLarge();
    void aClickOpensTheViewerWithAll();
    void theViewerFollowsTheDocument();

    void theCaretGoesFromPictureToPicture();
    void typingBetweenEndsTheGroup();
    void openedForEditingTheRestStays();
    void selectingAndCopying();
    void aFileDroppedAmongThem();
    void foldingAGroup();
    void patchedRowsAreWhatWholeOnesAre();

    void columnsKeepAGroupWhole();
    void columnsBreakBetweenRows();
    void theChipCountsThePictures();

    void missingPicturesKeepAPlace();
    void onlyPicturesOnTheScreenAreRead();
    void quittingWhilePicturesAreRead();
    void aLongGroupIsKept();
    void aNarrowerWindow();
    void zoomed();
    void inAFoldableSection();
    void inANoteBox();

    void restingOnAPictureShowsItLarge();
    void whatClosesTheLargeOne();
    void whereNothingIsEnlarged();
    void screenshots();

private:
    void picture(const QString &name, int width, int height, const QColor &color = Qt::darkCyan);
    void show(const QString &text, bool readOnly = true);
    // The view's pixels, once every picture has been read.
    QImage settled();
    std::vector<RenderedBlock::Figure> figures(int line) { return m_view->figuresAtLine(line); }
    QPoint pointOn(int line, int number);
    // Right click at a point: the texts of "Pictures Together" (* the one
    // in use), and chooses the one named.
    QStringList menuAt(const QPoint &point, const QString &choose = {},
                       QContextMenuEvent::Reason reason = QContextMenuEvent::Mouse);
    QWidget *peek() const { return m_view->window()->findChild<QWidget *>(QStringLiteral("PicturePeek")); }
    bool peekShows() const { return peek() && peek()->isVisible(); }
    void moveTo(const QPoint &point) { QTest::mouseMove(m_view->viewport(), point); }

    std::unique_ptr<QTemporaryDir> m_dir;
    QTemporaryDir m_data;
    std::unique_ptr<QTextDocument> m_doc;
    MarkdownModel *m_model = nullptr;
    std::unique_ptr<ProbeView> m_view;
};

void TestPictureGroups::initTestCase()
{
    QVERIFY(m_data.isValid());
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
}

void TestPictureGroups::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    const QString root = m_data.filePath(QString::fromLatin1(QTest::currentTestFunction()));
    QVERIFY(QDir().mkpath(root));
    Settings::instance().useFile(root + QStringLiteral("/settings.ini"));
    SessionManager::setDataDir(root + QStringLiteral("/data"));
    m_doc = std::make_unique<QTextDocument>();
    m_doc->setDocumentLayout(new DocumentLayout(m_doc.get()));
    m_model = new MarkdownModel(m_doc.get());
    m_view = std::make_unique<ProbeView>(m_model);
    m_view->setBaseDirectory(m_dir->path());
    m_view->resize(820, 900);
}

void TestPictureGroups::cleanup()
{
    m_view.reset();
    m_doc.reset();
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    m_dir.reset();
}

void TestPictureGroups::picture(const QString &name, int width, int height, const QColor &color)
{
    QImage image(width, height, QImage::Format_RGB32);
    QPainter painter(&image);
    QLinearGradient sky(0, 0, 0, height);
    sky.setColorAt(0, color.lighter(170));
    sky.setColorAt(1, color);
    painter.fillRect(image.rect(), sky);
    painter.setPen(QPen(Qt::white, qMax(2, height / 60)));
    painter.drawRect(image.rect().adjusted(height / 30, height / 30, -height / 30, -height / 30));
    painter.setBrush(color.darker(150));
    painter.drawEllipse(QPointF(width / 2.0, height / 2.0), height / 4.0, height / 4.0);
    painter.end();
    QVERIFY(image.save(m_dir->filePath(name)));
}

void TestPictureGroups::show(const QString &text, bool readOnly)
{
    m_doc->setPlainText(text);
    m_model->flush();
    m_view->setReadOnly(readOnly);
    m_view->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_view.get()));
    m_view->activateWindow();
    m_view->setFocus();
    settled();
}

QImage TestPictureGroups::settled()
{
    // (Large files are read on workers: painted again until nothing changes.)
    QImage last = m_view->grab().toImage();
    for (int i = 0; i < 100; ++i) {
        QThreadPool::globalInstance()->waitForDone(); // (However long it takes on a busy computer.)
        QTest::qWait(15);
        QImage now = m_view->grab().toImage();
        if (now == last && i > 1)
            break;
        last = now;
    }
    return last;
}

QPoint TestPictureGroups::pointOn(int line, int number)
{
    qreal top = 0;
    qreal bottom = 0;
    m_view->boundsOfLine(m_view->rowLines(line).first, &top, &bottom);
    const QRectF rect = figures(line).at(size_t(number)).rect;
    return QPoint(int(m_view->textMargin() + rect.center().x()), int(top + rect.center().y()));
}

QStringList TestPictureGroups::menuAt(const QPoint &point, const QString &choose, QContextMenuEvent::Reason reason)
{
    QStringList texts;
    QTimer::singleShot(0, this, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        if (auto *ways = menu->findChild<QMenu *>(QStringLiteral("PicturesTogether"))) {
            for (QAction *action : ways->actions()) {
                if (action->isSeparator())
                    continue;
                texts << (action->isChecked() ? QStringLiteral("*") : QString()) + action->text();
                if (action->text() == choose)
                    action->trigger();
            }
        }
        menu->close();
    });
    QContextMenuEvent event(reason, point, m_view->viewport()->mapToGlobal(point));
    QApplication::sendEvent(m_view->viewport(), &event);
    return texts;
}

// ---------------------------------------------------------------------------
// Which pictures stand together

void TestPictureGroups::whichPicturesStandTogether_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("groups");
    const auto row = [](const char *name, const char *text, const char *groups) {
        QTest::newRow(name) << QString::fromUtf8(text) << QString::fromUtf8(groups);
    };
    row("one paragraph", "![a](a.png) ![b](b.png)\n", "2");
    row("nothing between", "![a](a.png)![b](b.png)\n", "2");
    row("lines of a paragraph", "![a](a.png)\n![b](b.png)\n![c](c.png)\n", "3");
    row("paragraphs", "![a](a.png)\n\n![b](b.png)\n\n\n\n![c](c.png)\n", "3");
    row("paragraphs of several", "![a](a.png) ![b](b.png)\n\n![c](c.png)\n", "3");
    row("alone", "![a](a.png)\n", "");
    row("alone among text", "text\n\n![a](a.png)\n\ntext\n\n![b](b.png)\n", "");
    row("words beside one", "![a](a.png) and ![b](b.png)\n", "");
    row("words before", "See ![a](a.png) ![b](b.png)\n", "");
    row("text between", "![a](a.png)\n\ntext\n\n![b](b.png)\n\n![c](c.png)\n", "2");
    row("a heading between", "![a](a.png)\n![b](b.png)\n\n# H\n\n![c](c.png)\n![d](d.png)\n", "2,2");
    row("a rule between", "![a](a.png)\n\n---\n\n![b](b.png)\n", "");
    row("links", "[![a](a.png)](https://a.example) [![b](b.png)](https://b.example)\n", "2");
    row("html", "<p align=\"center\">\n  <img src=\"a.png\" alt=\"x > y\">\n  <img src='b.png'>\n</p>\n", "2");
    row("html line breaks", "<img src=\"a.png\"><br>\n<img src=\"b.png\">\n", "2");
    row("html without a paragraph", "<span>\n<img src=\"a.png\">\n<img src=\"b.png\">\n</span>\n", "");
    row("html caption", "<p><img src=\"a.png\"><b>one</b><img src=\"b.png\"></p>\n", "");
    row("a diagram between", "![a](a.png)\n\n```mermaid\ngraph LR\n A-->B\n```\n\n![b](b.png)\n", "");
    row("diagrams", "```mermaid\ngraph LR\n A-->B\n```\n\n```mermaid\ngraph LR\n A-->C\n```\n", "");
    row("formulas", "$x$ $y$\n\n$$z$$\n\n$$w$$\n", "");
    row("a formula beside", "![a](a.png) $x$ ![b](b.png)\n", "");
    row("a table", "| ![a](a.png) | ![b](b.png) |\n|---|---|\n| 1 | 2 |\n", "");
    row("list items", "- ![a](a.png)\n- ![b](b.png)\n", "");
    row("a quote", "> ![a](a.png)\n>\n> ![b](b.png)\n", "");
    row("in a section", "![a](a.png)\n\n<details>\n<summary>S</summary>\n\n![b](b.png)\n\n![c](c.png)\n\n</details>\n\n![d](d.png)\n", "2");
    row("a section in one block", "<details><summary>S</summary><img src=\"a.png\"><img src=\"b.png\"></details>\n", "");
    row("a note box", "> [!NOTE]\n> ![a](a.png)\n> ![b](b.png)\n", "");
    row("carried in the text", "![a](data:image/png;base64,AAAA) ![b](data:image/png;base64,BBBB)\n", "2");
    row("code", "`![a](a.png)` `![b](b.png)`\n", "");
}

void TestPictureGroups::whichPicturesStandTogether()
{
    QFETCH(QString, text);
    QTEST(groupsOf(text), "groups");
}

void TestPictureGroups::descriptionsAndPlaces()
{
    const rust::Vec<core::Block> blocks
        = parse(QStringLiteral("text\n\n![The *hill* &amp; sea](a.png \"title\")\n\n![](b.png \"Only a title\") ![](c.png)\n"));
    const QList<figures::PictureGroup> groups = figures::pictureGroups({blocks.data(), blocks.size()});
    QCOMPARE(groups.size(), 1);
    QCOMPARE(groups[0].firstBlock, 1);
    QCOMPARE(groups[0].lastBlock, 2);
    QCOMPARE(groups[0].pictures[0].description, QStringLiteral("The hill & sea"));
    QCOMPARE(groups[0].pictures[1].description, QStringLiteral("Only a title"));
    QCOMPARE(groups[0].pictures[2].description, QString());
    QCOMPARE(groups[0].pictures[0].id, figures::pictureId(QStringLiteral("a.png")));
    QCOMPARE(groups[0].pictures[2].block, 2);
    QVERIFY(groups[0].pictures[2].offset > groups[0].pictures[1].offset);
    // Very many are several groups.
    QCOMPARE(groupsOf(QStringLiteral("![a](a.png)\n\n").repeated(450)), QStringLiteral("200,200,50"));
}

// ---------------------------------------------------------------------------
// Where they go

void TestPictureGroups::rowsOfOneHeight_data()
{
    QTest::addColumn<QList<QSizeF>>("sizes");
    QTest::addColumn<int>("width");
    QTest::newRow("four photos, narrow") << QList<QSizeF>{{1600, 1067}, {1600, 1067}, {1600, 900}, {800, 800}} << 380;
    QTest::newRow("two photos") << QList<QSizeF>{{1600, 1067}, {1600, 1067}} << 700;
    QTest::newRow("ten mixed") << QList<QSizeF>{{1600, 400}, {300, 900}, {1000, 1000}, {640, 480}, {1920, 1080},
                                                {1080, 1920}, {500, 500}, {2000, 300}, {900, 600}, {90, 400}} << 720;
    QTest::newRow("small ones") << QList<QSizeF>{{120, 90}, {100, 100}, {130, 90}} << 700;
    QTest::newRow("a wide one") << QList<QSizeF>{{4000, 100}, {800, 600}} << 500;
    QTest::newRow("a hundred") << QList<QSizeF>(100, {1600, 1067}) << 700;
}

void TestPictureGroups::rowsOfOneHeight()
{
    QFETCH(QList<QSizeF>, sizes);
    QFETCH(int, width);
    const std::vector<QSizeF> own(sizes.begin(), sizes.end());
    Options options;
    options.width = width;
    options.lineHeight = 24;
    options.mostHeight = 600;
    options.captionHeight = [](int, qreal) { return 20.0; };
    for (const qreal size : {1.0, 0.5, 2.0}) {
        options.size = size;
        const together::Layout layout = together::layOut(own, options);
        QCOMPARE(layout.cells.size(), own.size());
        qreal under = -1;
        for (const together::Row &row : layout.rows) {
            QVERIFY(row.top > under);
            under = row.bottom;
            qreal highest = 0;
            for (int i = row.first; i <= row.last; ++i)
                highest = qMax(highest, layout.cells[i].picture.height());
            qreal right = -1;
            for (int i = row.first; i <= row.last; ++i) {
                const together::Cell &cell = layout.cells[i];
                // In order, apart, in the column; whole, as they are, and
                // never larger than they are.
                QVERIFY(cell.picture.left() > right);
                right = cell.picture.right();
                QVERIFY(right <= width + 0.5);
                QCOMPARE(cell.box, cell.picture);
                QVERIFY(qAbs(cell.picture.width() / cell.picture.height() - own[i].width() / own[i].height())
                        < 0.02 * own[i].width() / own[i].height());
                QVERIFY(cell.picture.width() <= own[i].width() + 0.01);
                QVERIFY(cell.picture.height() <= 600.01);
                // As high as the row, but for one that is itself lower or as wide as the column.
                QVERIFY(cell.picture.height() > highest - 0.5 || cell.picture.height() > own[i].height() - 0.5
                        || cell.picture.width() > width - 1);
                // Its text is under it.
                QCOMPARE(cell.caption.top(), row.top + highest);
                QCOMPARE(cell.caption.left(), cell.picture.left());
            }
        }
        QCOMPARE(layout.height, under);
        // The last row is no higher than the one before.
        if (layout.rows.size() > 1) {
            const auto heightOf = [&](const together::Row &row) { return row.bottom - 20 - row.top; };
            QVERIFY(heightOf(layout.rows.back()) <= heightOf(layout.rows[layout.rows.size() - 2]) + 0.01);
        }
    }
    // Two photographs stand beside each other, not one below the other.
    options.size = 1;
    if (qstrcmp(QTest::currentDataTag(), "two photos") == 0)
        QCOMPARE(together::layOut(own, options).rows.size(), size_t(1));
}

void TestPictureGroups::aRowIsSizedInSteps()
{
    const std::vector<QSizeF> own{{1600, 1067}, {1600, 1067}, {1600, 900}, {800, 800}};
    for (const auto how : {PicturesTogether::SideBySide, PicturesTogether::OneLarge, PicturesTogether::EqualTiles}) {
        Options options;
        options.together = how;
        options.width = 700;
        options.mostHeight = 600;
        // Down to the least, and up to the most: each step shows, and there is an end.
        int steps = 0;
        for (auto next = together::nextSize(own, options, -1); next; next = together::nextSize(own, options, -1)) {
            const qreal before = together::layOut(own, options).cells[0].box.width() + together::layOut(own, options).large.width();
            options.size = *next;
            const qreal after = together::layOut(own, options).cells[0].box.width() + together::layOut(own, options).large.width();
            QVERIFY2(after <= before, qPrintable(nameOf(how)));
            QVERIFY(++steps < 30);
        }
        QVERIFY2(steps > 0, qPrintable(nameOf(how)));
        steps = 0;
        for (auto next = together::nextSize(own, options, 1); next; next = together::nextSize(own, options, 1)) {
            QVERIFY(*next > options.size);
            options.size = *next;
            QVERIFY(++steps < 60);
        }
        QVERIFY2(steps > 0, qPrintable(nameOf(how)));
    }
}

void TestPictureGroups::equalTilesFillTheRow()
{
    const std::vector<QSizeF> own{{1600, 1067}, {400, 1600}, {1600, 300}, {800, 800}};
    Options options;
    options.together = PicturesTogether::EqualTiles;
    options.width = 380;
    const together::Layout layout = together::layOut(own, options);
    QCOMPARE(layout.rows.size(), size_t(2)); // As drawn: two and two.
    for (const together::Cell &cell : layout.cells) {
        QCOMPARE(cell.box.size(), layout.cells[0].box.size());
        QVERIFY(cell.picture.adjusted(-0.01, -0.01, 0.01, 0.01).contains(cell.box)); // Cut, not squeezed.
        QVERIFY(cell.caption.isNull());
    }
    QVERIFY(qAbs(layout.cells[1].box.right() - 380) < 0.01);
    for (size_t i = 0; i < own.size(); ++i)
        QVERIFY(qAbs(layout.cells[i].picture.width() * own[i].height() - layout.cells[i].picture.height() * own[i].width()) < 1);
}

void TestPictureGroups::oneLargeKeepsItsRoom()
{
    const std::vector<QSizeF> own{{1600, 1067}, {400, 1600}, {1600, 300}, {800, 800}, {60, 40}};
    Options options;
    options.together = PicturesTogether::OneLarge;
    options.width = 500;
    options.mostHeight = 600;
    options.captionHeight = [](int, qreal) { return 20.0; };
    const together::Layout first = together::layOut(own, options);
    QCOMPARE(first.cells.size(), own.size());
    for (int large = 0; large < int(own.size()); ++large) {
        options.large = large;
        const together::Layout layout = together::layOut(own, options);
        // The small ones stay where they are: under the pointer that goes through them.
        for (size_t i = 0; i < own.size(); ++i)
            QCOMPARE(layout.cells[i].box, first.cells[i].box);
        QCOMPARE(layout.height, first.height);
        QVERIFY(layout.large.bottom() < layout.rows[0].top);
        QVERIFY(layout.large.width() <= qMin(500.0, own[large].width()) + 0.01);
        QVERIFY(layout.largeCaption.top() >= layout.rows.back().bottom);
    }
}

// ---------------------------------------------------------------------------
// In the view

void TestPictureGroups::paragraphsOfPicturesAreOneRow()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800, Qt::darkBlue);
    show(QStringLiteral("Before\n\n![one](a.png)\n\n![two](b.png)\n\nAfter\n"));
    QCOMPARE(m_view->rowLines(2), std::pair(2, 4));
    QCOMPARE(m_view->rowLines(4), std::pair(2, 4));
    QCOMPARE(m_view->rowLines(6), std::pair(6, 6));
    const auto shown = figures(2);
    QCOMPARE(int(shown.size()), 2);
    QCOMPARE(shown[0].rect.top(), shown[1].rect.top());
    QVERIFY(shown[0].rect.right() < shown[1].rect.left());
    QVERIFY(shown[1].rect.right() <= m_view->textWidth() + 0.5);
    // Both fill the column between them.
    QVERIFY(shown[1].rect.right() > m_view->textWidth() - 2);
    // Drawn where they say: the colours of each.
    const QImage image = settled();
    const QPoint a = pointOn(2, 0);
    const QPoint b = pointOn(2, 1);
    const QColor inA = image.pixelColor(m_view->viewport()->mapTo(m_view.get(), a) * image.devicePixelRatio());
    const QColor inB = image.pixelColor(m_view->viewport()->mapTo(m_view.get(), b) * image.devicePixelRatio());
    QVERIFY(inA.green() > inA.red() + 30 && inB.blue() > inB.green() + 30);
}

void TestPictureGroups::linesOfOneParagraph()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n![two](a.png)\n![three](a.png)\n"));
    QCOMPARE(int(figures(0).size()), 3);
    QCOMPARE(figures(0)[0].rect.top(), figures(0)[1].rect.top());
    QCOMPARE(figures(0)[0].rect.size(), figures(0)[1].rect.size());
}

void TestPictureGroups::badgesAndWordsStayAsTheyAre()
{
    picture(QStringLiteral("badge.png"), 90, 20);
    picture(QStringLiteral("a.png"), 1200, 800);
    const auto heights = [this] {
        QList<QRectF> rects;
        for (const int line : {0, 2, 4, 6}) {
            for (const auto &figure : figures(line))
                rects.append(figure.rect);
        }
        return rects;
    };
    const QString text = QStringLiteral("![build](badge.png) ![tests](badge.png) ![docs](badge.png)\n\n"
                                        "words\n\n![a](a.png) beside words\n\n![a](a.png)\n");
    show(text);
    const QList<QRectF> now = heights();
    QCOMPARE(now.size(), 5);
    QCOMPARE(now[0].size(), QSizeF(90, 20));
    QVERIFY(menuAt(pointOn(0, 1)).isEmpty()); // (There is nothing to choose for badges.)
    // The same as with pictures one below the other, to the pixel.
    const QImage before = settled();
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("below"));
    QCOMPARE(heights(), now);
    QCOMPARE(settled(), before);
}

void TestPictureGroups::eachWayAsChosenInPreferences()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("tall.png"), 500, 1000);
    show(QStringLiteral("![one](a.png)\n\n![two](tall.png)\n\n![three](a.png)\n\n![four](a.png)\n\nEnd\n"));
    const qreal column = m_view->textWidth();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 6));
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("large"));
    settled();
    auto shown = figures(0);
    QCOMPARE(int(shown.size()), 4);
    QVERIFY(shown[0].rect.width() > 2 * shown[1].rect.width());
    QVERIFY(shown[0].rect.bottom() < shown[1].rect.top());
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("tiles"));
    settled();
    shown = figures(0);
    QCOMPARE(shown[0].rect.size(), shown[1].rect.size());
    QVERIFY(shown[1].rect.right() <= column + 0.5);
    const qreal tile = shown[0].rect.width();
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("below"));
    settled();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 0));
    QCOMPARE(int(figures(2).size()), 1);
    QVERIFY(figures(0)[0].rect.width() > 1.2 * tile);
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("side"));
    settled();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 6));
    // What a file from elsewhere may say is as the default.
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("nonsense"));
    QCOMPARE(m_view->rowLines(0), std::pair(0, 6));
}

void TestPictureGroups::preferencesHaveBothSettings()
{
    PreferencesDialog::showPage(nullptr, QStringLiteral("markdown"));
    QWidget *dialog = nullptr;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (widget->objectName() == QLatin1String("PreferencesDialog") && widget->isVisible())
            dialog = widget;
    }
    QVERIFY(dialog);
    auto *ways = dialog->findChild<QComboBox *>(QString::fromLatin1(key::picturesTogether));
    QVERIFY(ways);
    QStringList texts;
    for (int i = 0; i < ways->count(); ++i)
        texts << ways->itemText(i);
    QCOMPARE(texts, (QStringList{QStringLiteral("Side by Side"), QStringLiteral("One Large, the Rest Small"),
                                 QStringLiteral("Equal Tiles"), QStringLiteral("One Below the Other")}));
    QCOMPARE(ways->currentIndex(), 0);
    ways->setCurrentIndex(1);
    QCOMPARE(Settings::instance().value(key::picturesTogether).toString(), QStringLiteral("large"));
    auto *enlarge = dialog->findChild<QAbstractButton *>(QString::fromLatin1(key::enlargePictures));
    QVERIFY(enlarge && enlarge->isChecked());
    enlarge->click();
    QVERIFY(!Settings::instance().flag(key::enlargePictures));
    if (const QString shots = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !shots.isEmpty()) {
        ways->setCurrentIndex(0);
        enlarge->click();
        for (QScrollArea *area : dialog->findChildren<QScrollArea *>()) {
            if (area->isAncestorOf(ways))
                area->ensureWidgetVisible(enlarge, 0, 150);
        }
        dialog->grab().save(shots + QStringLiteral("/preferences.png"));
    }
    dialog->close();
}

void TestPictureGroups::theMenuChoosesForOneGroup()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n\nText\n\n![three](a.png)\n![four](b.png)\n"));
    const QStringList all = menuAt(pointOn(0, 1));
    QCOMPARE(all, (QStringList{QStringLiteral("Side by Side"), QStringLiteral("One Large, the Rest Small"),
                               QStringLiteral("Equal Tiles"), QStringLiteral("One Below the Other"),
                               QStringLiteral("*As in Preferences")}));
    menuAt(pointOn(0, 1), QStringLiteral("One Below the Other"));
    settled();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 0));
    QCOMPARE(m_view->rowLines(2), std::pair(2, 2));
    QCOMPARE(int(figures(6).size()), 2);
    QCOMPARE(figures(6)[0].rect.top(), figures(6)[1].rect.top()); // The other group is as it was.
    // From any of its pictures, shown one below the other too.
    QCOMPARE(menuAt(pointOn(2, 0)).at(3), QStringLiteral("*One Below the Other"));
    menuAt(pointOn(2, 0), QStringLiteral("Equal Tiles"));
    settled();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 2));
    QCOMPARE(figures(0)[0].rect.size(), figures(0)[1].rect.size());
    // The preference is of the others now.
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("below"));
    settled();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 2));
    QVERIFY(figures(6)[0].rect.bottom() <= figures(6)[1].rect.top());
    menuAt(pointOn(0, 0), QStringLiteral("As in Preferences"));
    settled();
    QCOMPARE(m_view->rowLines(0), std::pair(0, 0));
}

void TestPictureGroups::theMenuIsForGroupsOnly()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\nText\n\n![two](a.png)\n\n![three](a.png)\n"));
    QVERIFY(menuAt(pointOn(0, 0)).isEmpty());
    qreal top = 0;
    qreal bottom = 0;
    m_view->boundsOfLine(2, &top, &bottom);
    QVERIFY(menuAt(QPoint(60, int(top) + 5)).isEmpty());
    m_view->boundsOfLine(4, &top, &bottom);
    QVERIFY(!menuAt(pointOn(4, 0)).isEmpty());
    QVERIFY(menuAt(QPoint(60, int(bottom) + 30)).isEmpty());
    // The menu key: where the caret is, wherever the pointer is.
    m_view->setReadOnly(false);
    QTextCursor at(m_doc.get());
    m_view->setTextCursor(at);
    QVERIFY(menuAt(pointOn(4, 0), {}, QContextMenuEvent::Keyboard).isEmpty());
    for (const int position : {m_doc->findBlockByNumber(4).position(), m_doc->findBlockByNumber(6).position(),
                               m_doc->findBlockByNumber(6).position() + m_doc->findBlockByNumber(6).length() - 1}) {
        at.setPosition(position);
        m_view->setTextCursor(at);
        QVERIFY(!menuAt(QPoint(5, 5), {}, QContextMenuEvent::Keyboard).isEmpty());
    }
}

// Text edited around a group, a picture added at its end or put before it:
// what was chosen for it stays.
void TestPictureGroups::aChoiceStaysThroughEdits()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800);
    picture(QStringLiteral("c.png"), 1200, 800);
    show(QStringLiteral("Intro\n\n![one](a.png)\n\n![two](b.png)\n\nEnd\n"));
    menuAt(pointOn(2, 0), QStringLiteral("Equal Tiles"));
    settled();
    const auto tiles = [this](int line, int count) {
        settled();
        const auto shown = figures(line);
        return int(shown.size()) == count && menuAt(pointOn(line, 0)).contains(QStringLiteral("*Equal Tiles"));
    };
    QVERIFY(tiles(2, 2));
    const auto replace = [this](const QString &before, const QString &after) {
        const QTextCursor found = m_doc->find(before);
        QVERIFY(!found.isNull());
        QTextCursor(found).insertText(after);
        m_model->flush();
    };
    replace(QStringLiteral("Intro"), QStringLiteral("Another\n\ntext before it ![c](c.png)\n\nIntro"));
    QVERIFY(tiles(6, 2));
    replace(QStringLiteral("![two](b.png)"), QStringLiteral("![two](b.png)\n\n![three](c.png)"));
    QVERIFY(tiles(6, 3));
    replace(QStringLiteral("![one](a.png)"), QStringLiteral("![zero](c.png)\n\n![one](a.png)"));
    QVERIFY(tiles(6, 4));
    // Chosen again, it is kept once: by the picture that is the first now.
    menuAt(pointOn(6, 0), QStringLiteral("One Large, the Rest Small"));
    settled();
    menuAt(pointOn(6, 0), QStringLiteral("As in Preferences"));
    settled();
    QVERIFY(menuAt(pointOn(6, 0)).contains(QStringLiteral("*As in Preferences")));
}

void TestPictureGroups::choicesComeBackInEachView()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800);
    const QString path = m_dir->filePath(QStringLiteral("notes.md"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# Title\n\n![a](a.png)\n\n![b](b.png)\n\ntext\n");
    }
    const auto open = [&]() -> DocumentTab * {
        auto *window = new MainWindow;
        window->resize(1500, 800);
        window->show();
        if (!window->openFile(path))
            return nullptr;
        DocumentTab *tab = window->currentTab();
        tab->setViewMode(DocumentTab::ViewMode::Visual);
        if (!QTest::qWaitForWindowExposed(window))
            return nullptr;
        window->grab();
        return tab;
    };
    const QList<std::pair<QString, int>> group{{figures::pictureId(QStringLiteral("a.png")), 1},
                                               {figures::pictureId(QStringLiteral("b.png")), 1}};
    DocumentTab *tab = open();
    QVERIFY(tab);
    GroupChoice below;
    below.together = PicturesTogether::OneBelowTheOther;
    GroupChoice large;
    large.together = PicturesTogether::OneLarge;
    large.large = 2;
    large.size = 0.8;
    const auto rowsOf = [](DocumentTab *t) {
        const auto *view = static_cast<ProbeView *>(t->visualView());
        return view->rowLines(2);
    };
    tab->file()->readingLayouts()->setGroupChoice(tab->layoutView(), group, below);
    QCOMPARE(rowsOf(tab), std::pair(2, 2));
    tab->setColumns(true);
    tab->setReadColumns(2);
    QCOMPARE(tab->layoutView().columns, 2);
    tab->file()->readingLayouts()->setGroupChoice(tab->layoutView(), group, large);
    QCOMPARE(rowsOf(tab), std::pair(2, 4));
    delete SessionManager::instance().windows().first();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(TextFile::all().isEmpty());

    tab = open();
    QVERIFY(tab);
    QCOMPARE(rowsOf(tab), std::pair(2, 2));
    tab->setColumns(true);
    tab->setReadColumns(2);
    QCOMPARE(tab->layoutView().columns, 2);
    QCOMPARE(rowsOf(tab), std::pair(2, 4));
    tab->visualView()->grab();
    const auto shown = tab->visualView()->figuresAtLine(2);
    QCOMPARE(int(shown.size()), 2);
    QVERIFY(shown[1].rect.width() > shown[0].rect.width()); // The second is the large one.
    QCOMPARE(tab->file()->readingLayouts()->groupChoices(tab->layoutView()).value(group[0].first).value(1), large);
    // Forget Changes takes it too.
    tab->file()->readingLayouts()->forget(tab->layoutView());
    QVERIFY(!tab->file()->readingLayouts()->groupChoices({2, {}}).value(group[0].first).value(1).together.has_value()
            || tab->file()->readingLayouts()->groupChoices({2, {}}).value(group[0].first).value(1) == below);
}

void TestPictureGroups::olderFilesAndUnknownWays()
{
    const QString folder = m_dir->filePath(QStringLiteral("x.md.layout"));
    const QList<std::pair<QString, int>> group{{QStringLiteral("p:a.png"), 1}, {QStringLiteral("p:b.png"), 1}};
    const QString file = folder + QStringLiteral("/reading/scroll.json");
    const auto read = [&] {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    };
    {
        // A file with sizes alone has no word of groups, as the version before wrote it.
        ReadingLayouts layouts;
        layouts.setFolder(folder);
        layouts.setFigureScale({0, {}}, QStringLiteral("p:a.png"), 1, 0.5);
        QVERIFY(layouts.flush());
        QVERIFY(!read().contains(QStringLiteral("pictureGroups")));
    }
    {
        ReadingLayouts layouts;
        layouts.setFolder(folder);
        QVERIFY(layouts.groupChoices({0, {}}).isEmpty());
        QCOMPARE(layouts.figureScales({0, {}}).value(QStringLiteral("p:a.png")).value(1), 0.5);
        GroupChoice tiles;
        tiles.together = PicturesTogether::EqualTiles;
        layouts.setGroupChoice({0, {}}, group, tiles);
        QVERIFY(layouts.flush());
        QCOMPARE(read().value(QStringLiteral("pictureGroups")).toArray().size(), 1);
    }
    // A way of a later version stays in the file, and shows as in Preferences here.
    QJsonObject json = read();
    QJsonArray groups = json.value(QStringLiteral("pictureGroups")).toArray();
    QJsonObject entry = groups[0].toObject();
    entry[QStringLiteral("address")] = QStringLiteral("later.png");
    entry[QStringLiteral("show")] = QStringLiteral("spiral");
    groups.append(entry);
    json[QStringLiteral("pictureGroups")] = groups;
    QFile f(file);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(json).toJson());
    f.close();
    ReadingLayouts layouts;
    layouts.setFolder(folder);
    QCOMPARE(layouts.groupChoices({0, {}}).value(QStringLiteral("p:a.png")).value(1).together, PicturesTogether::EqualTiles);
    QVERIFY(!layouts.groupChoices({0, {}}).value(QStringLiteral("p:later.png")).value(1).together);
    layouts.setFigureScale({0, {}}, QStringLiteral("p:a.png"), 1, 0.7);
    QVERIFY(layouts.flush());
    QVERIFY(QJsonDocument(read()).toJson().contains("spiral"));
}

void TestPictureGroups::theBarSizesTheGroup()
{
    for (const char *const name : {"a.png", "b.png", "c.png"})
        picture(QLatin1String(name), 1200, 800);
    m_view->resize(1100, 900);
    show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n\n![three](c.png)\n"));
    const qreal fitted = figures(0)[0].rect.height();
    moveTo(pointOn(0, 1));
    auto *bar = m_view->viewport()->findChild<QWidget *>(QStringLiteral("FigureBar"));
    QVERIFY(bar && bar->isVisible());
    const auto button = [&](const char *text) {
        for (QToolButton *b : bar->findChildren<QToolButton *>()) {
            if (b->text() == QString::fromUtf8(text))
                return b;
        }
        return static_cast<QToolButton *>(nullptr);
    };
    QVERIFY(button("−") && button("−")->isEnabled() && !button("Fit")->isEnabled());
    QTest::mouseClick(button("−"), Qt::LeftButton);
    // The whole row is lower, and the bar stays on the picture.
    auto shown = figures(0);
    QVERIFY(shown[0].rect.height() < fitted * 0.95);
    QCOMPARE(shown[0].rect.height(), shown[1].rect.height());
    QCOMPARE(shown[0].rect.height(), shown[2].rect.height());
    QVERIFY(bar->isVisible());
    QVERIFY(button("Fit")->isEnabled());
    // Down to the least, where it can still be made larger again.
    for (int i = 0; i < 30 && button("−")->isEnabled(); ++i)
        QTest::mouseClick(button("−"), Qt::LeftButton);
    QVERIFY(!button("−")->isEnabled());
    QVERIFY(figures(0)[0].rect.height() < fitted * 0.5);
    moveTo(QPoint(3, 880));
    QVERIFY(!bar->isVisible());
    moveTo(pointOn(0, 1));
    QVERIFY(bar->isVisible() && button("+")->isEnabled());
    QTest::mouseClick(button("Fit"), Qt::LeftButton);
    QCOMPARE(figures(0)[0].rect.height(), fitted);
}

void TestPictureGroups::aClickShowsTheSmallOneLarge()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800);
    picture(QStringLiteral("c.png"), 1200, 800);
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("large"));
    for (const bool readOnly : {true, false}) {
        show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n\n![three](c.png)\n\nEnd\n"), readOnly);
        const qreal large = figures(0)[0].rect.width();
        const QPoint small = pointOn(0, 1);
        moveTo(small);
        QCOMPARE(m_view->viewport()->cursor().shape(), Qt::PointingHandCursor);
        QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, small);
        settled();
        QCOMPARE(figures(0)[1].rect.width(), large);
        QVERIFY(figures(0)[0].rect.width() < large / 2);
        QVERIFY(m_view->window()->findChildren<ImageViewer *>().isEmpty());
        QCOMPARE(m_view->expandedBlockCount(), 0);
        if (!readOnly) // The caret went to it.
            QCOMPARE(m_doc->findBlock(m_view->textCursor().position()).blockNumber(), 2);
        // Kept in the layout, by the same small one again nothing changes.
        QTest::qWait(QApplication::doubleClickInterval() + 20);
        QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, QPoint(int(m_view->textMargin()) + 60, 60));
        const auto viewers = m_view->window()->findChildren<ImageViewer *>();
        QCOMPARE(viewers.size(), readOnly ? 1 : 0); // (On the large one: the viewer, at it.)
        if (readOnly) {
            QCOMPARE(viewers.first()->index(), 1);
            delete viewers.first();
        }
        QTest::qWait(QApplication::doubleClickInterval() + 20);
        QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, pointOn(0, 0));
        settled();
        QCOMPARE(figures(0)[0].rect.width(), large);
    }
}

void TestPictureGroups::aClickOpensTheViewerWithAll()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1000, 800);
    picture(QStringLiteral("c.png"), 900, 800);
    show(QStringLiteral("![one](a.png)\n\n![gone](missing.png)\n\n![two](b.png) ![three](c.png)\n"));
    QCOMPARE(int(figures(0).size()), 4);
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, pointOn(0, 2));
    const auto viewers = m_view->window()->findChildren<ImageViewer *>();
    QCOMPARE(viewers.size(), 1);
    ImageViewer *viewer = viewers.first();
    QCOMPARE(viewer->count(), 3); // (Not the one that is not there.)
    QCOMPARE(viewer->index(), 1);
    QCOMPARE(viewer->image().size(), QSize(1000, 800));
    // Its arrows go through them, and only the one shown is held.
    QTest::keyClick(viewer, Qt::Key_Right);
    QCOMPARE(viewer->index(), 2);
    QCOMPARE(viewer->image().size(), QSize(900, 800));
    QTest::keyClick(viewer, Qt::Key_Left);
    QTest::keyClick(viewer, Qt::Key_Left);
    QCOMPARE(viewer->image().size(), QSize(1200, 800));
    for (const ImageViewer::Entry &entry : viewer->pictures())
        QVERIFY(entry.image.isNull());
    delete viewer;
}

void TestPictureGroups::theViewerFollowsTheDocument()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1000, 800);
    ItemRequest request;
    m_view->setItemHandler([&request](const ItemRequest &r) {
        request = r;
        return true;
    });
    show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n"));
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, pointOn(0, 1));
    QVERIFY(request.make && request.set);
    QCOMPARE(request.index, 1);
    QCOMPARE(std::pair(request.firstLine, request.lastLine), std::pair(0, 2));
    std::unique_ptr<QDialog> dialog(request.make(nullptr));
    auto *viewer = qobject_cast<ImageViewer *>(dialog.get());
    QVERIFY(viewer);
    // The first goes: the viewer has the other.
    m_doc->setPlainText(QStringLiteral("![two](b.png)\n"));
    m_model->flush();
    const ItemRefresh now = request.refresh(viewer, {}, 0, 0);
    QCOMPARE(now.status, ItemRefresh::Status::Shown);
    QCOMPARE(viewer->count(), 1);
    QCOMPARE(viewer->image().size(), QSize(1000, 800));
}

// ---------------------------------------------------------------------------
// Editing

void TestPictureGroups::theCaretGoesFromPictureToPicture()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("Text\n\n![one](a.png)\n\n![two](a.png)\n\nEnd\n"), false);
    // (Only a column says where in a row its caret is drawn.)
    m_view->setReadMode(true);
    m_view->setReadColumns(1);
    settled();
    QTextCursor at(m_doc.get());
    at.setPosition(4);
    m_view->setTextCursor(at);
    const auto lineNow = [this] { return m_view->textCursor().blockNumber(); };
    const auto caretX = [this] { return m_view->caretViewRect(m_view->textCursor().position()).left(); };
    QTest::keyClick(m_view.get(), Qt::Key_Right); // Before the first...
    QCOMPARE(lineNow(), 2);
    const qreal before = caretX();
    QTest::keyClick(m_view.get(), Qt::Key_Right); // ... after it ...
    QCOMPARE(lineNow(), 2);
    const qreal after = caretX();
    QVERIFY(after > before + 100);
    QTest::keyClick(m_view.get(), Qt::Key_Right); // ... before and after the second ...
    QCOMPARE(lineNow(), 4);
    QVERIFY(caretX() > after);
    QTest::keyClick(m_view.get(), Qt::Key_Right);
    QCOMPARE(lineNow(), 4);
    QTest::keyClick(m_view.get(), Qt::Key_Right); // ... and the text after them.
    QCOMPARE(lineNow(), 6);
    QCOMPARE(m_view->rowLines(2), std::pair(2, 4)); // One row all the time.
    QTest::keyClick(m_view.get(), Qt::Key_Left);
    QTest::keyClick(m_view.get(), Qt::Key_Left);
    QCOMPARE(lineNow(), 4);
    QTest::keyClick(m_view.get(), Qt::Key_Home);
    QCOMPARE(lineNow(), 2);
    QTest::keyClick(m_view.get(), Qt::Key_End);
    QCOMPARE(lineNow(), 4);
    // Up and down leave the group.
    QTest::keyClick(m_view.get(), Qt::Key_Up);
    QCOMPARE(lineNow(), 0);
    QTest::keyClick(m_view.get(), Qt::Key_Down);
    QVERIFY(lineNow() == 2 || lineNow() == 4);
    // A click beside each half of a picture.
    m_view->setReadMode(false);
    settled();
    const QRectF second = figures(2)[1].rect;
    const QPoint middle = pointOn(2, 1);
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, middle - QPoint(int(second.width() / 4), 0));
    QCOMPARE(m_view->textCursor().position(), m_doc->findBlockByNumber(4).position());
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, middle + QPoint(int(second.width() / 4), 0));
    QCOMPARE(m_view->textCursor().position(), m_doc->findBlockByNumber(4).position() + int(qstrlen("![two](a.png)")));
}

void TestPictureGroups::typingBetweenEndsTheGroup()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](a.png)\n\n![three](a.png)\n"), false);
    QCOMPARE(m_view->rowLines(0), std::pair(0, 4));
    QTextCursor at(m_doc.get());
    at.setPosition(m_doc->findBlockByNumber(0).length() - 1);
    m_view->setTextCursor(at);
    QTest::keyClick(m_view.get(), Qt::Key_X);
    QCOMPARE(m_doc->firstBlock().text(), QStringLiteral("![one](a.png)x"));
    m_model->flush();
    QCOMPARE(m_view->expandedBlockCount(), 0);
    QCOMPARE(m_view->rowLines(0), std::pair(0, 0));
    QCOMPARE(m_view->rowLines(2), std::pair(2, 4)); // The others stay together.
    // Taken away again, they are one group again.
    QTest::keyClick(m_view.get(), Qt::Key_Backspace);
    m_model->flush();
    QCOMPARE(m_doc->firstBlock().text(), QStringLiteral("![one](a.png)"));
    QCOMPARE(m_view->rowLines(0), std::pair(0, 4));
    // Enter after one of two in a paragraph: still a group, and at once.
    show(QStringLiteral("![one](a.png) ![two](a.png)\n"), false);
    at = QTextCursor(m_doc.get());
    at.setPosition(int(qstrlen("![one](a.png) ")));
    m_view->setTextCursor(at);
    QTest::keyClick(m_view.get(), Qt::Key_Return);
    QCOMPARE(int(figures(0).size()), 2);
    m_model->flush();
    QCOMPARE(int(figures(0).size()), 2);
}

void TestPictureGroups::openedForEditingTheRestStays()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](a.png)\n\n![three](a.png)\n\n![four](a.png)\n"), false);
    QTest::mouseDClick(m_view->viewport(), Qt::LeftButton, {}, pointOn(0, 1));
    QCOMPARE(m_view->expandedBlockCount(), 1);
    const int line = m_view->textCursor().blockNumber();
    QCOMPARE(line, 2);
    QCOMPARE(m_view->rowLines(0), std::pair(0, 0));
    QCOMPARE(m_view->rowLines(4), std::pair(4, 6));
    m_view->grab();
    QTest::keyClick(m_view.get(), Qt::Key_Escape);
    QCOMPARE(m_view->rowLines(0), std::pair(0, 6));
    QCOMPARE(int(figures(0).size()), 4);
    // The caret on the blank line between two parts them, to type there.
    QTextCursor at(m_doc->findBlockByNumber(3));
    m_view->setTextCursor(at);
    QCOMPARE(m_view->rowLines(0), std::pair(0, 2));
    QCOMPARE(m_view->rowLines(4), std::pair(4, 6));
    QCOMPARE(int(figures(0).size()), 2);
    QTest::keyClicks(m_view.get(), QStringLiteral("between"));
    m_model->flush();
    QCOMPARE(m_doc->toPlainText(), QStringLiteral("![one](a.png)\n\n![two](a.png)\n\nbetween\n\n![three](a.png)\n\n![four](a.png)\n"));
    QCOMPARE(m_view->rowLines(0), std::pair(0, 2));
}

void TestPictureGroups::selectingAndCopying()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    const QString text = QStringLiteral("Before\n\n![one](a.png)\n\n![two](a.png)\n\nAfter\n");
    show(text, false);
    const QImage plain = settled();
    // Dragged from the middle of the first to past the second.
    const QPoint from = pointOn(2, 0) - QPoint(int(figures(2)[0].rect.width() / 3), 0);
    const QPoint to = pointOn(2, 1) + QPoint(int(figures(2)[1].rect.width() / 3), 0);
    QTest::mousePress(m_view->viewport(), Qt::LeftButton, {}, from);
    QTest::mouseMove(m_view->viewport(), (from + to) / 2);
    QTest::mouseMove(m_view->viewport(), to);
    QTest::mouseRelease(m_view->viewport(), Qt::LeftButton, {}, to);
    QCOMPARE(m_view->textCursor().selectedText().replace(QChar::ParagraphSeparator, u'\n'),
             QStringLiteral("![one](a.png)\n\n![two](a.png)"));
    m_view->copy();
    QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("![one](a.png)\n\n![two](a.png)"));
    QVERIFY(settled() != plain); // (Marked.)
    // Deleted together.
    QTest::keyClick(m_view.get(), Qt::Key_Delete);
    m_model->flush();
    QVERIFY(!m_doc->toPlainText().contains(QStringLiteral("a.png")));
    QVERIFY(m_doc->toPlainText().startsWith(QStringLiteral("Before\n")));
}

// Shift and a drop link the file where it falls: beside the picture under the
// pointer, on the side the pointer is on.
void TestPictureGroups::aFileDroppedAmongThem()
{
    for (const char *name : {"a.png", "b.png", "c.png"})
        picture(QLatin1String(name), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n"), false);
    m_view->setMarkdownEditing(true); // (As a tab does.)
    m_view->setDocumentPath(m_dir->filePath(QStringLiteral("notes.md")));
    const QPointF at = pointOn(0, 1) + QPointF(figures(0)[1].rect.width() / 4, 0);
    QMimeData files;
    files.setUrls({QUrl::fromLocalFile(m_dir->filePath(QStringLiteral("c.png")))});
    QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &files, Qt::LeftButton, Qt::ShiftModifier);
    QApplication::sendEvent(m_view->viewport(), &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(at, Qt::CopyAction, &files, Qt::LeftButton, Qt::ShiftModifier);
    QApplication::sendEvent(m_view->viewport(), &drop);
    QCOMPARE(m_doc->findBlockByNumber(0).text(), QStringLiteral("![one](a.png)"));
    const QString line = m_doc->findBlockByNumber(2).text();
    QVERIFY2(line.startsWith(QLatin1String("![two](b.png)![")) && line.endsWith(QLatin1String("(c.png)")), qPrintable(line));
    m_model->flush();
    settled();
    QCOMPARE(int(figures(0).size()), 3);
}

void TestPictureGroups::foldingAGroup()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](a.png)\n\n![three](a.png)\n\nEnd\n"));
    QVERIFY(m_view->setFolded(0, true));
    QCOMPARE(m_view->rowLines(4), std::pair(0, 4));
    QCOMPARE(m_view->chipTextAt(0), QStringLiteral("3 images\none"));
    QVERIFY(m_view->setFolded(0, false));
    QCOMPARE(m_view->foldCount(), 0);
    QCOMPARE(int(figures(0).size()), 3);
    m_view->collapseAllBlocks();
    QCOMPARE(m_view->chipTextAt(0), QStringLiteral("3 images\none"));
    // Its chip is one thing: a click opens it whole.
    m_view->grab();
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, m_view->foldSpotRect(0).center());
    QCOMPARE(m_view->foldCount(), 0);
    QCOMPARE(m_view->rowLines(0), std::pair(0, 4));
}

void TestPictureGroups::patchedRowsAreWhatWholeOnesAre()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("One\n\n![1](a.png)\n\n![2](a.png)\n\nTwo\n\n![3](a.png)\n![4](a.png)\n\n![5](a.png)\n\nThree\n"), false);
    const auto check = [this] {
        const QString patched = m_view->rowsDigest();
        m_view->rebuildRowsFully();
        return patched == m_view->rowsDigest();
    };
    const auto typeAt = [this](int line, const QString &text) {
        QTextCursor at(m_doc->findBlockByNumber(line));
        at.movePosition(QTextCursor::EndOfBlock);
        m_view->setTextCursor(at);
        QTest::keyClicks(m_view.get(), text);
    };
    typeAt(6, QStringLiteral(" more"));
    QVERIFY(m_view->lastEditPatchedRows());
    QVERIFY(check());
    m_model->flush();
    typeAt(0, QStringLiteral(" more"));
    QVERIFY(m_view->lastEditPatchedRows());
    QTest::keyClick(m_view.get(), Qt::Key_Return);
    QVERIFY(check());
    QTest::keyClicks(m_view.get(), QStringLiteral("and"));
    QVERIFY(check());
    m_model->flush();
    QVERIFY(check());
    const int line = m_doc->find(QStringLiteral("![4]")).blockNumber();
    typeAt(line, QStringLiteral("z"));
    QVERIFY(check());
    m_view->grab();
    m_model->flush();
    QVERIFY(check());
    m_doc->undo();
    QVERIFY(check());
    m_view->grab();
    m_model->flush();
    QVERIFY(check());
}

// ---------------------------------------------------------------------------
// Columns

static const QString paragraph
    = QStringLiteral("The antenna stands on a hill west of the village. It turns automatically and follows the satellite "
                     "from horizon to horizon, notwithstanding the wind, which is considerable in autumn.\n\n");

void TestPictureGroups::columnsKeepAGroupWhole()
{
    for (const char *const name : {"a.png", "b.png", "c.png", "d.png"})
        picture(QLatin1String(name), 1200, 800);
    m_view->resize(1300, 700);
    int moved = 0;
    for (int before = 1; before <= 14; ++before) {
        m_view->setReadMode(false);
        show(paragraph.repeated(before) + QStringLiteral("![1](a.png)\n\n![2](b.png)\n\n![3](c.png)\n\n![4](d.png)\n\n")
             + paragraph.repeated(12));
        m_view->setReadMode(true);
        settled();
        const int row = m_view->rowOfLine(2 * before);
        QCOMPARE(m_view->rowLines(2 * before), std::pair(2 * before, 2 * before + 6));
        const int height = [&] {
            const auto shown = figures(2 * before);
            return int(shown.back().rect.bottom());
        }();
        int pieces = 0;
        const md::Screen &screen = m_view->readScreen();
        for (size_t c = 0; c < screen.columns.size(); ++c) {
            const auto &segments = screen.columns[c].segments;
            for (const md::Segment &segment : segments) {
                if (segment.row != row || segment.part != md::Segment::Part::Row)
                    continue;
                ++pieces;
                QCOMPARE(segment.yFrom, 0);
                QVERIFY(segment.yTo >= height); // Not split.
            }
            moved += c == 1 && !segments.empty() && segments.front().part == md::Segment::Part::FromNote;
        }
        QVERIFY(pieces <= 1);
    }
    QVERIFY(moved > 0); // (Some did not fit where they were.)
    m_view->setReadMode(false);
}

void TestPictureGroups::columnsBreakBetweenRows()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    QString text = paragraph;
    for (int i = 0; i < 24; ++i)
        text += QStringLiteral("![picture %1](a.png)\n\n").arg(i + 1);
    m_view->resize(1300, 600);
    show(text + paragraph);
    m_view->setReadMode(true);
    settled();
    const int row = m_view->rowOfLine(2);
    std::vector<QRectF> pictures;
    for (const auto &figure : figures(2))
        pictures.push_back(figure.rect);
    QCOMPARE(int(pictures.size()), 24);
    int reached = 0;
    for (int page = 0; page < 20 && reached < int(pictures.back().bottom()); ++page) {
        const md::Screen screen = m_view->readScreen();
        for (const auto &column : screen.columns) {
            for (const md::Segment &segment : column.segments) {
                if (segment.row != row)
                    continue;
                QVERIFY(segment.yFrom <= reached + 1);
                for (const QRectF &rect : pictures)
                    QVERIFY2(segment.yTo <= rect.top() + 1 || segment.yTo >= rect.bottom() - 1,
                             qPrintable(QStringLiteral("cut at %1").arg(segment.yTo)));
                reached = qMax(reached, segment.yTo);
            }
        }
        m_view->readPageForward();
    }
    QVERIFY(reached >= int(pictures.back().bottom()));
    m_view->setReadMode(false);
}

void TestPictureGroups::theChipCountsThePictures()
{
    for (const char *const name : {"a.png", "b.png", "c.png"})
        picture(QLatin1String(name), 1200, 800);
    m_view->resize(1300, 700);
    ItemRequest request;
    m_view->setItemHandler([&request](const ItemRequest &r) {
        request = r;
        return true;
    });
    for (int before = 1; before <= 14; ++before) {
        m_view->setReadMode(false);
        show(paragraph.repeated(before) + QStringLiteral("![1](a.png)\n\n![2](b.png)\n\n![3](c.png)\n\n") + paragraph.repeated(12));
        m_view->setReadMode(true);
        settled();
        const auto &segments = m_view->readScreen().columns[0].segments;
        for (int i = 0; i < int(segments.size()); ++i) {
            if (segments[i].part != md::Segment::Part::Chip)
                continue;
            const QRect box = m_view->readSegmentRect(0, i);
            QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, QPoint(box.left() + 20, box.top() + 10));
            QVERIFY(request.make);
            std::unique_ptr<QDialog> dialog(request.make(nullptr));
            auto *viewer = qobject_cast<ImageViewer *>(dialog.get());
            QCOMPARE(viewer->count(), 3);
            QCOMPARE(viewer->index(), 0);
            QVERIFY(!viewer->image().isNull());
            if (const QString shots = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !shots.isEmpty())
                settled().save(shots + QStringLiteral("/columns-moved-group.png"));
            m_view->setReadMode(false);
            return;
        }
    }
    QFAIL("No group moved on to the next column");
}

// ---------------------------------------------------------------------------
// What is not there, and what is not looked at

void TestPictureGroups::missingPicturesKeepAPlace()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![gone](missing.png)\n\nText\n\n![x](no1.png) ![y](no2.png)\n"));
    QCOMPARE(int(figures(0).size()), 2);
    QVERIFY(figures(0)[1].rect.width() > 50);
    QCOMPARE(figures(0)[1].rect.top(), figures(0)[0].rect.top());
    // Nothing to see at all: the small marks, as now.
    qreal top = 0;
    qreal bottom = 0;
    m_view->boundsOfLine(6, &top, &bottom);
    QVERIFY(bottom - top < 80);
    // The picture comes: it has its own shape.
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, pointOn(0, 1));
    QVERIFY(m_view->window()->findChildren<ImageViewer *>().isEmpty());
}

void TestPictureGroups::onlyPicturesOnTheScreenAreRead()
{
    QString text;
    for (int i = 0; i < 100; ++i) {
        picture(QStringLiteral("p%1.png").arg(i), 640, 420);
        text += QStringLiteral("![p%1](p%1.png)\n\n").arg(i);
    }
    const int before = RenderedBlock::pictureFileReads();
    show(text);
    const int read = RenderedBlock::pictureFileReads() - before;
    const RenderedBlock *block = m_view->renderedBlockOfLine(0);
    QVERIFY(block && block->isPictureGroup());
    QCOMPARE(block->groupCount(), 100);
    const auto shown = figures(0);
    qsizetype onScreen = 0;
    qsizetype all = 0;
    for (const auto &figure : shown) {
        const qsizetype bytes = qsizetype(figure.rect.width() * figure.rect.height() * 4);
        all += bytes;
        if (figure.rect.top() < m_view->viewport()->height())
            onScreen += bytes;
    }
    QVERIFY(onScreen < all * 0.7);
    QVERIFY(block->heldPictureBytes() <= onScreen * 1.1);
    const auto seen = std::count_if(shown.begin(), shown.end(), [this](const auto &figure) {
        return figure.rect.top() < m_view->viewport()->height();
    });
    QVERIFY2(read > 0 && read <= seen, qPrintable(QStringLiteral("%1 read, %2 seen").arg(read).arg(seen)));
    m_view->scrollToEnd();
    settled();
    QVERIFY(block->heldPictureBytes() > 0);
}

// In programs of their own, which end soon after the pictures are asked for:
// they are not read any more by the time the application goes (it would crash
// now and then: see DiagramNotifier::finishWorkBeforeTheApp()).
void TestPictureGroups::quittingWhilePicturesAreRead()
{
    for (int i = 0; i < 4; ++i)
        picture(QStringLiteral("p%1.png").arg(i), 5000, 4000);
    std::vector<std::unique_ptr<QProcess>> programs;
    for (int round = 0; round < 3; ++round) {
        auto program = std::make_unique<QProcess>();
        program->setProcessChannelMode(QProcess::MergedChannels);
        program->start(QCoreApplication::applicationFilePath(),
                       {quitWhileReading, m_dir->path(), QString::number(round * 20)});
        programs.push_back(std::move(program));
    }
    for (const auto &program : programs) {
        QVERIFY(program->waitForFinished(60000));
        const QByteArray said = program->readAll();
        QVERIFY2(program->exitStatus() == QProcess::NormalExit, said.constData());
        QVERIFY2(program->exitCode() == 0, said.constData());
    }
}

// Typing beside a group of more pictures than the view's cache could hold
// does not make the group again; and it keeps those drawn last only.
void TestPictureGroups::aLongGroupIsKept()
{
    QString text;
    for (int i = 0; i < 200; ++i) {
        picture(QStringLiteral("p%1.png").arg(i), 640, 420);
        text += QStringLiteral("![p%1](p%1.png)\n\n").arg(i);
    }
    show(text + QStringLiteral("Words\n"));
    const RenderedBlock *block = m_view->renderedBlockOfLine(0);
    QVERIFY(block && block->isPictureGroup());
    QCOMPARE(block->groupCount(), 200);
    qreal all = 0;
    for (const auto &figure : figures(0))
        all += figure.rect.width() * figure.rect.height() * 4;
    QVERIFY(all > 48 << 20); // (Or this shows nothing.)
    const qsizetype screen = qsizetype(m_view->viewport()->width()) * m_view->viewport()->height() * 4;
    for (int y = 0; y <= m_view->verticalScrollBar()->maximum(); y += m_view->viewport()->height() / 2) {
        m_view->verticalScrollBar()->setValue(y);
        settled();
    }
    block = m_view->renderedBlockOfLine(0);
    QVERIFY(block->heldPictureBytes() > 0);
    QVERIFY(block->heldPictureBytes() <= qMax<qsizetype>(12 << 20, 2 * screen));

    QVERIFY(block->isPictureGroup());
    const int made = m_view->renderCount();
    for (int i = 0; i < 5; ++i) {
        QTextCursor cursor(m_doc.get());
        cursor.movePosition(QTextCursor::End);
        cursor.movePosition(QTextCursor::PreviousCharacter);
        cursor.insertText(QStringLiteral("x"));
        m_model->flush();
        settled();
    }
    QVERIFY2(m_view->renderCount() - made <= 6, qPrintable(QString::number(m_view->renderCount() - made)));
}

void TestPictureGroups::aNarrowerWindow()
{
    for (const char *const name : {"a.png", "b.png", "c.png"})
        picture(QLatin1String(name), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n\n![three](c.png)\n\nEnd\n"));
    const auto inColumn = [this] {
        const auto shown = figures(0);
        return shown.size() == 3 && std::all_of(shown.begin(), shown.end(), [this](const auto &figure) {
            return figure.rect.right() <= m_view->textWidth() + 0.5 && figure.rect.width() > 40;
        });
    };
    QVERIFY(inColumn());
    QCOMPARE(figures(0)[0].rect.top(), figures(0)[2].rect.top());
    for (const int width : {600, 420, 260, 900}) {
        m_view->resize(width, 700);
        settled();
        QVERIFY2(inColumn(), qPrintable(QString::number(width)));
    }
}

// ---------------------------------------------------------------------------
// Pointing at a picture

// The text zoomed: the pictures stay in the column, and what is under them
// grows with the text.
void TestPictureGroups::zoomed()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](a.png)\n\ntext\n"));
    const qreal width = figures(0)[0].rect.width();
    const auto under = [this] {
        qreal top = 0;
        qreal bottom = 0;
        m_view->boundsOfLine(0, &top, &bottom);
        return bottom - top - figures(0)[0].rect.height();
    };
    const qreal description = under();
    QFont font = m_view->font();
    font.setPointSizeF(font.pointSizeF() * 2);
    m_view->setFont(font);
    settled();
    QCOMPARE(int(figures(0).size()), 2);
    QCOMPARE(figures(0)[0].rect.top(), figures(0)[1].rect.top());
    QVERIFY(qAbs(figures(0)[0].rect.width() - width) < width * 0.1);
    QVERIFY(figures(0)[1].rect.right() <= m_view->textWidth() + 0.5);
    QVERIFY2(under() > description * 1.4, qPrintable(QStringLiteral("%1 -> %2").arg(description).arg(under())));
}

// In an open section the group stands further in, and so does everything
// that goes by where its pictures are; a closed section hides it.
void TestPictureGroups::inAFoldableSection()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800, QColor(0x5f, 0x8f, 0xc8));
    const QString group = QStringLiteral("![one](a.png)\n\n![two](b.png)\n");
    const QString text = group + QStringLiteral("\n<details open>\n<summary>More</summary>\n\n") + group + QStringLiteral("\n</details>\n\nEnd\n");
    const qreal in = RenderedBlock::sectionIndent(1);
    QVERIFY(in > 0);
    m_view->resize(820, 1700); // (Both groups on the screen.)
    for (const char *const way : {"side", "large", "tiles"}) {
        Settings::instance().setValue(key::picturesTogether, QLatin1String(way));
        for (const bool columns : {false, true}) {
            m_view->setReadMode(columns);
            if (columns)
                m_view->setReadColumns(1);
            show(text);
            QCOMPARE(m_view->rowLines(7), std::pair(7, 9));
            const auto outside = figures(0);
            const auto inside = figures(7);
            QCOMPARE(int(inside.size()), 2);
            QCOMPARE(inside[0].rect.left(), outside[0].rect.left() + in);
            for (const auto &figure : inside)
                QVERIFY(figure.rect.right() <= m_view->textWidth() + 0.5);
            if (columns)
                continue;
            // Drawn there: nothing in the room before it, the picture right after.
            const QImage image = settled();
            const qreal ratio = image.devicePixelRatio();
            const QPoint middle = pointOn(7, 0);
            const int left = int(m_view->textMargin() + inside[0].rect.left());
            const auto pixel = [&](int x) {
                return image.pixelColor(m_view->viewport()->mapTo(m_view.get(), QPoint(x, middle.y())) * ratio);
            };
            QCOMPARE(pixel(left - 4), theme::color(theme::Role::editor));
            QVERIFY(pixel(left + 4) != theme::color(theme::Role::editor));
        }
    }
    // The menu, the caret and the viewer find them where they are.
    m_view->setReadMode(false);
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("side"));
    show(text, false);
    const QRectF second = figures(7)[1].rect;
    QVERIFY(!menuAt(pointOn(7, 1) - QPoint(int(second.width() / 2) - 2, 0)).isEmpty());
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, pointOn(7, 1) - QPoint(int(second.width() / 2) - 2, 0));
    QCOMPARE(m_view->textCursor().position(), m_doc->findBlockByNumber(9).position());
    // Closed, there is nothing of it; open again, all of it.
    m_view->setReadOnly(true);
    m_view->setTextCursor(QTextCursor(m_doc.get()));
    QVERIFY(m_view->setFolded(4, true));
    settled();
    QCOMPARE(m_view->rowLines(7).first, 4);
    QCOMPARE(int(figures(0).size()), 2);
    QVERIFY(m_view->setFolded(4, false));
    settled();
    QCOMPARE(int(figures(7).size()), 2);
    if (const QString shots = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !shots.isEmpty())
        settled().save(shots + QStringLiteral("/in-a-section.png"));
}

// The pictures of a note box, like those of any quote, are in its text: each
// as wide as fits, one below the other.
void TestPictureGroups::inANoteBox()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    show(QStringLiteral("> [!NOTE]\n> ![one](a.png)\n>\n> ![two](a.png)\n\n![three](a.png)\n\n![four](a.png)\n"));
    const auto inside = figures(0);
    QCOMPARE(int(inside.size()), 2);
    QVERIFY(inside[1].rect.top() >= inside[0].rect.bottom());
    QVERIFY(inside[0].rect.right() <= m_view->textWidth());
    QVERIFY(menuAt(pointOn(0, 0)).isEmpty());
    // Those after the box are a group of their own.
    QCOMPARE(m_view->rowLines(5), std::pair(5, 7));
    const auto after = figures(5);
    QCOMPARE(int(after.size()), 2);
    QCOMPARE(after[0].rect.top(), after[1].rect.top());
    if (const QString shots = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !shots.isEmpty())
        settled().save(shots + QStringLiteral("/note-box.png"));
}

void TestPictureGroups::restingOnAPictureShowsItLarge()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("b.png"), 1200, 800, Qt::darkBlue);
    m_view->resize(1100, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](b.png)\n\n![three](a.png)\n\n") + paragraph.repeated(6));
    QWidget *const focus = QApplication::focusWidget();
    for (int i = 0; i < 3; ++i) {
        const QPoint at = pointOn(0, i);
        const QRectF small = figures(0)[size_t(i)].rect;
        moveTo(at);
        QVERIFY(!peekShows()); // Not at once.
        QTRY_VERIFY_WITH_TIMEOUT(peekShows(), 3000);
        const QRect frame = peek()->geometry();
        QVERIFY(m_view->rect().contains(frame));
        QVERIFY(!frame.contains(m_view->viewport()->mapTo(m_view.get(), at)));
        QVERIFY(frame.width() > small.width() * 1.2);
        QVERIFY(peek()->testAttribute(Qt::WA_TransparentForMouseEvents));
        QCOMPARE(QApplication::focusWidget(), focus);
        // Sharp: the picture's own colour in its middle, not a small one's.
        QTest::qWait(20);
        QVERIFY(peekShows()); // It stays.
        moveTo(at + QPoint(4, 4));
        QVERIFY(peekShows());
        moveTo(QPoint(5, 795));
        QVERIFY(!peekShows());
    }
}

void TestPictureGroups::whatClosesTheLargeOne()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    m_view->resize(1100, 800);
    show(QStringLiteral("![one](a.png)\n\n![two](a.png)\n\n![three](a.png)\n\n") + paragraph.repeated(20));
    const QPoint at = pointOn(0, 0);
    const auto open = [&] {
        moveTo(QPoint(5, 795));
        moveTo(at);
        return QTest::qWaitFor([this] { return peekShows(); }, 3000);
    };
    QVERIFY(open());
    QTest::keyClick(m_view.get(), Qt::Key_Shift);
    QVERIFY(!peekShows());
    QVERIFY(open());
    QWheelEvent wheel(at, m_view->viewport()->mapToGlobal(at), {}, QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(m_view->viewport(), &wheel);
    QVERIFY(!peekShows());
    m_view->scrollToLine(0);
    QVERIFY(open());
    m_view->resize(1090, 800);
    QVERIFY(!peekShows());
    settled();
    QVERIFY(open());
    // A click closes it, and opens the viewer as ever.
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, at);
    QVERIFY(!peekShows());
    const auto viewers = m_view->window()->findChildren<ImageViewer *>();
    QCOMPARE(viewers.size(), 1);
    delete viewers.first();
    QTest::qWait(700); // (Nothing comes back by itself.)
    QVERIFY(!peekShows());
    // Turned off while it shows.
    QVERIFY(open());
    Settings::instance().setValue(key::enlargePictures, false);
    QVERIFY(!peekShows());
    QVERIFY(!open());
}

void TestPictureGroups::whereNothingIsEnlarged()
{
    picture(QStringLiteral("a.png"), 1200, 800);
    picture(QStringLiteral("own.png"), 200, 150);
    picture(QStringLiteral("small.png"), 60, 40);
    m_view->resize(1100, 800);
    show(QStringLiteral("![own](own.png)\n\nText ![small](small.png)\n\n![a](a.png) words\n"));
    // Pictures at their own size.
    moveTo(pointOn(0, 0));
    QTest::qWait(700);
    QVERIFY(!peekShows());
    moveTo(pointOn(2, 0));
    QTest::qWait(700);
    QVERIFY(!peekShows());
    // With a button held, as in a drag.
    const QPoint at = pointOn(4, 0);
    QTest::mousePress(m_view->viewport(), Qt::LeftButton, {}, QPoint(200, 200));
    moveTo(at);
    QTest::qWait(700);
    QVERIFY(!peekShows());
    QTest::mouseRelease(m_view->viewport(), Qt::LeftButton, {}, at);
}

// Set VN_SCREENSHOT_DIR to look at each way.
void TestPictureGroups::screenshots()
{
    const QString shots = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (shots.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR is not set");
    picture(QStringLiteral("a.png"), 1500, 1000, QColor(0x5f, 0x8f, 0xc8));
    picture(QStringLiteral("b.png"), 1500, 1000, QColor(0x14, 0x20, 0x50));
    picture(QStringLiteral("c.png"), 1700, 1000, QColor(0x3f, 0x82, 0x70));
    picture(QStringLiteral("d.png"), 800, 860, QColor(0xb0, 0xb0, 0xc8));
    const QString text
        = QStringLiteral("## The station\n\n") + paragraph
          + QStringLiteral("![The antenna on the hill](a.png)\n\n![A pass at night](b.png)\n\n![First picture of the ground](c.png)\n\n"
                           "![Contacts per day](d.png)\n\n")
          + paragraph + QStringLiteral("## Before each contact\n\n- Check the clock\n- Point the antenna\n\n") + paragraph.repeated(4);
    for (const char *const way : {"side", "large", "tiles", "below"}) {
        Settings::instance().setValue(key::picturesTogether, QLatin1String(way));
        m_view->setReadMode(false);
        m_view->resize(820, 900);
        show(text);
        settled().save(shots + QStringLiteral("/scroll-%1.png").arg(QLatin1String(way)));
        m_view->resize(1000, 640);
        m_view->setReadMode(true);
        m_view->setReadColumns(2);
        settled().save(shots + QStringLiteral("/columns-%1.png").arg(QLatin1String(way)));
    }
    m_view->setReadMode(false);
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("side"));
    // Pointed at: the bar, and then the large one.
    m_view->resize(1000, 640);
    m_view->setReadMode(true);
    m_view->setReadColumns(2);
    show(text);
    int line = 4;
    moveTo([&] {
        for (int c = 0; c < 2; ++c) {
            const auto &segments = m_view->readScreen().columns[c].segments;
            for (int i = 0; i < int(segments.size()); ++i) {
                if (segments[i].row == m_view->rowOfLine(line) && segments[i].part == md::Segment::Part::Row) {
                    const QRect rect = m_view->readSegmentRect(c, i);
                    return (rect.topLeft() + figures(line)[1].rect.center()).toPoint();
                }
            }
        }
        return QPoint();
    }());
    QTRY_VERIFY_WITH_TIMEOUT(peekShows(), 3000);
    m_view->grab().save(shots + QStringLiteral("/columns-peek.png"));
    moveTo(QPoint(5, 5));
    m_view->setReadMode(false);
    // Editable, with a caret and a selection in the group; one picture gone.
    m_view->resize(820, 800);
    show(QString(text).replace(QStringLiteral("c.png"), QStringLiteral("gone.png")), false);
    QTextCursor at(m_doc->findBlockByNumber(4));
    m_view->setTextCursor(at);
    QTest::keyClick(m_view.get(), Qt::Key_Right, Qt::ShiftModifier);
    settled().save(shots + QStringLiteral("/editable-selection-missing.png"));
    moveTo(pointOn(4, 0));
    QTRY_VERIFY_WITH_TIMEOUT(peekShows(), 3000);
    m_view->grab().save(shots + QStringLiteral("/scroll-bar-and-peek.png"));
    moveTo(QPoint(5, 790));
    // The menu.
    QTimer::singleShot(0, this, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        auto *ways = menu->findChild<QMenu *>(QStringLiteral("PicturesTogether"));
        QVERIFY(ways);
        menu->grab().save(shots + QStringLiteral("/menu.png"));
        ways->grab().save(shots + QStringLiteral("/menu-pictures-together.png"));
        menu->close();
    });
    const QPoint point = pointOn(4, 0);
    QContextMenuEvent event(QContextMenuEvent::Mouse, point, m_view->viewport()->mapToGlobal(point));
    QApplication::sendEvent(m_view->viewport(), &event);
}

// See quittingWhilePicturesAreRead().
static int runAndQuit(const QStringList &arguments)
{
    // (The last added is the first called: this one comes after the app's.)
    qAddPostRoutine([] {
        if (QThreadPool::globalInstance()->activeThreadCount() > 0) {
            qWarning("Still reading as the application goes");
            std::_Exit(3);
        }
    });
    QTextDocument document;
    document.setDocumentLayout(new DocumentLayout(&document));
    auto *model = new MarkdownModel(&document);
    ProbeView view(model);
    view.setBaseDirectory(arguments.at(2));
    view.resize(820, 900);
    document.setPlainText(QStringLiteral("![](p0.png)\n\n![](p1.png)\n\n![](p2.png)\n\n![](p3.png)\n"));
    model->flush();
    view.setReadOnly(true);
    view.show();
    view.grab();
    QTest::qWait(arguments.at(3).toInt());
    return 0;
}

int main(int argc, char *argv[])
{
    QTEST_MAIN_SETUP()
    const QStringList arguments = QCoreApplication::arguments();
    if (arguments.value(1) == quitWhileReading && arguments.size() == 4)
        return runAndQuit(arguments);
    TestPictureGroups test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}
#include "test_picture_groups.moc"
