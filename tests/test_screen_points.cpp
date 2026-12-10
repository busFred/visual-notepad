// Documents are as many pixels on screen everywhere: on a screen of 72 points
// to the inch, as Qt's macOS screens are, the document views draw a point
// 96/72 times larger (theme::screenPointScale). ctest runs this twice, on a
// screen of 96 dpi and on one of 72 (offscreen-72dpi.json), and both runs
// must find the same pixels.
#include "DocumentTab.h"
#include "MainWindow.h"
#include "Settings.h"
#include "Theme.h"
#include "editor/TextView.h"
#include "markdown/BlockRenderer.h"
#include "markdown/VisualView.h"
#include "print/PrintSettings.h"

#include <QApplication>
#include <QFile>
#include <QFontInfo>
#include <QScreen>
#include <QTemporaryDir>
#include <QTest>

using namespace vn;

class TestScreenPoints : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void scaleFollowsTheScreen();
    void viewsHaveTheSamePixels();
    void zoomAndChosenSizesHaveTheSamePixels();
    void printSizesStayInPoints();

private:
    DocumentTab *openTab();

    QTemporaryDir m_dir;
    int m_count = 0;
    MainWindow *m_window = nullptr;
};

// Hard line breaks would hide a change of width: these lines wrap.
static const QString paragraph = QStringLiteral(
    "The quick brown fox jumps over the lazy dog while the five boxing wizards jump quickly; "
    "pack my box with five dozen liquor jugs, and sphinx of black quartz, judge my vow.");

void TestScreenPoints::initTestCase()
{
    QVERIFY(m_dir.isValid());
    qInfo() << "screen dpi" << QGuiApplication::primaryScreen()->logicalDotsPerInchY();
}

void TestScreenPoints::init()
{
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings%1.ini").arg(m_count++)));
    theme::apply(*qApp);
}

void TestScreenPoints::cleanup()
{
    delete m_window;
    m_window = nullptr;
}

DocumentTab *TestScreenPoints::openTab()
{
    const QString path = m_dir.filePath(QStringLiteral("doc%1.md").arg(m_count));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return nullptr;
    file.write((QStringLiteral("# Title\n\n") + paragraph + u'\n').toUtf8());
    file.close();
    m_window = new MainWindow;
    m_window->resize(900, 700);
    if (!m_window->openFile(path))
        return nullptr;
    m_window->show();
    if (!QTest::qWaitForWindowExposed(m_window))
        return nullptr;
    DocumentTab *tab = m_window->currentTab();
    if (!tab)
        return nullptr;
    tab->setViewMode(DocumentTab::ViewMode::SourceVisual);
    QTest::qWait(50);
    return tab;
}

void TestScreenPoints::scaleFollowsTheScreen()
{
    const int dpi = qRound(QGuiApplication::primaryScreen()->logicalDotsPerInchY());
    QCOMPARE(theme::screenPointScale(), dpi == 72 ? 96.0 / 72 : 1.0);
}

// The source view's and the Visual view's text, its line breaks and the
// diagrams' least text size: the same pixels at 72 dpi as at 96.
void TestScreenPoints::viewsHaveTheSamePixels()
{
    DocumentTab *tab = openTab();
    QVERIFY(tab);
    TextView *source = tab->sourceView();
    VisualView *visual = tab->visualView();
    QVERIFY(visual);
    QCOMPARE(QFontInfo(source->font()).pixelSize(), 12); // 9 pt at 96 dpi
    QCOMPARE(source->fontMetrics().height(), 12);
    QTRY_VERIFY(visual->renderedBlockOfLine(2));
    QCOMPARE(visual->rendersDiagramTextFloor(), 0.9 * 14); // 10.35 pt at 96 dpi, footnote size
    const RenderedBlock *block = visual->renderedBlockOfLine(2);
    const auto end = block->caretRect(int(paragraph.size()));
    QVERIFY(end);
    // Its height and where its last line ends: the same line height and
    // line breaks.
    QCOMPARE(block->height(), 92.125);
    QCOMPARE(qRound(end->left()), 188);
    QCOMPARE(qRound(end->top()), 66);
}

// Zoom and the sizes chosen in Preferences are in points and percent as
// everywhere; drawn, they have the same pixels.
void TestScreenPoints::zoomAndChosenSizesHaveTheSamePixels()
{
    Settings::instance().setValue(key::fontSize, 12);
    Settings::instance().setValue(key::textFontSize, 12);
    DocumentTab *tab = openTab();
    QVERIFY(tab);
    QCOMPARE(QFontInfo(tab->sourceView()->font()).pixelSize(), 16); // 12 pt at 96 dpi
    QCOMPARE(tab->visualView()->rendersDiagramTextFloor(), 0.9 * 16);
    // The diagrams' text size setting is in points too.
    Settings::instance().setValue(key::diagramFontSize, 12);
    QCOMPARE(tab->visualView()->rendersDiagramTextFloor(), 16.0);
    tab->setZoom(150);
    QCOMPARE(tab->zoom(), 150);
    QCOMPARE(QFontInfo(tab->sourceView()->font()).pixelSize(), 24);
}

// Printing is in points, whatever the screen: "As in Visual" is the text
// font's size.
void TestScreenPoints::printSizesStayInPoints()
{
    QCOMPARE(print::TextSizes::visualBody(), 9 * 1.15);
    QCOMPARE(print::TextSizes::visualCode(), 9.0);
}

QTEST_MAIN(TestScreenPoints)
#include "test_screen_points.moc"
