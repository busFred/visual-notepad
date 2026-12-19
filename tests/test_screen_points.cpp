// Documents are as many pixels on screen everywhere: on a screen of 72 points
// to the inch, as Qt's macOS screens are, the document views draw a point
// 96/72 times larger (theme::screenPointScale). ctest runs this twice, on a
// screen of 96 dpi and on one of 72 (offscreen-72dpi.json). Each run checks
// its sizes against the fonts' own metrics at 96 dpi; the first records what
// it measured (VN_SCREEN_POINTS_RECORD) and the second must measure the same.
// No pixel counts are written here: they depend on the platform's font engine.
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
#include <QFontMetricsF>
#include <QJsonDocument>
#include <QJsonObject>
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
    void viewsHaveThePixelsOf96Dpi();
    void zoomAndChosenSizesHaveThePixelsOf96Dpi();
    void printSizesStayInPoints();
    void matchesTheRunAt96Dpi(); // (Last: compares what the others measured.)

private:
    DocumentTab *openTab();

    QTemporaryDir m_dir;
    int m_count = 0;
    MainWindow *m_window = nullptr;
    QJsonObject m_measured;
};

// Hard line breaks would hide a change of width: these lines wrap.
static const QString paragraph = QStringLiteral(
    "The quick brown fox jumps over the lazy dog while the five boxing wizards jump quickly; "
    "pack my box with five dozen liquor jugs, and sphinx of black quartz, judge my vow.");

static qreal screenDpi()
{
    return QGuiApplication::primaryScreen()->logicalDotsPerInchY();
}

// `font` as a 96 dpi screen draws it, made on this one: its points times
// 96 / this screen's dpi.
static QFont at96Dpi(QFont font)
{
    font.setPointSizeF(font.pointSizeF() * 96 / screenDpi());
    return font;
}

void TestScreenPoints::initTestCase()
{
    QVERIFY(m_dir.isValid());
    qInfo() << "screen dpi" << screenDpi();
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
    QCOMPARE(theme::screenPointScale(), qRound(screenDpi()) == 72 ? 96.0 / 72 : 1.0);
}

// The source view's and the Visual view's text and the diagrams' least text
// size have the pixels of 96 dpi.
void TestScreenPoints::viewsHaveThePixelsOf96Dpi()
{
    DocumentTab *tab = openTab();
    QVERIFY(tab);
    TextView *source = tab->sourceView();
    VisualView *visual = tab->visualView();
    QVERIFY(visual);
    const QFont code = at96Dpi(theme::editorFont());
    QCOMPARE(QFontInfo(source->font()).pixelSize(), QFontInfo(code).pixelSize());
    QCOMPARE(QFontMetricsF(source->font()).height(), QFontMetricsF(code).height());
    QCOMPARE(QFontMetricsF(source->font()).horizontalAdvance(paragraph),
             QFontMetricsF(code).horizontalAdvance(paragraph));
    // (The diagrams' least text size is that of footnotes, 0.9 of the body's.)
    QCOMPARE(visual->rendersDiagramTextFloor(), 0.9 * QFontInfo(at96Dpi(theme::textFont())).pixelSize());

    // Recorded for matchesTheRunAt96Dpi: the paragraph's height and where its
    // last line ends (its line height and line breaks).
    QTRY_VERIFY(visual->renderedBlockOfLine(2));
    const RenderedBlock *block = visual->renderedBlockOfLine(2);
    const auto end = block->caretRect(int(paragraph.size()));
    QVERIFY(end);
    m_measured[QStringLiteral("paragraphHeight")] = block->height();
    m_measured[QStringLiteral("paragraphEndX")] = end->left();
    m_measured[QStringLiteral("paragraphEndY")] = end->top();
    m_measured[QStringLiteral("sourceLineHeight")] = QFontMetricsF(source->font()).height();
}

// Zoom and the sizes chosen in Preferences are in points and percent as
// everywhere; drawn, they have the pixels of 96 dpi.
void TestScreenPoints::zoomAndChosenSizesHaveThePixelsOf96Dpi()
{
    Settings::instance().setValue(key::fontSize, 12);
    Settings::instance().setValue(key::textFontSize, 12);
    DocumentTab *tab = openTab();
    QVERIFY(tab);
    QFont code = theme::editorFont();
    QCOMPARE(code.pointSizeF(), 12.0);
    QCOMPARE(QFontInfo(tab->sourceView()->font()).pixelSize(), QFontInfo(at96Dpi(code)).pixelSize());
    QCOMPARE(tab->visualView()->rendersDiagramTextFloor(), 0.9 * QFontInfo(at96Dpi(theme::textFont())).pixelSize());
    // The diagrams' text size setting is in points too.
    Settings::instance().setValue(key::diagramFontSize, 12);
    QCOMPARE(tab->visualView()->rendersDiagramTextFloor(), 12 * 96 / 72.0);
    tab->setZoom(150);
    QCOMPARE(tab->zoom(), 150);
    // (The zoom is the source view's: the Visual view keeps its own.)
    QCOMPARE(tab->visualView()->rendersDiagramTextFloor(), 12 * 96 / 72.0);
    code.setPointSizeF(code.pointSizeF() * 1.5);
    QCOMPARE(QFontInfo(tab->sourceView()->font()).pixelSize(), QFontInfo(at96Dpi(code)).pixelSize());
    m_measured[QStringLiteral("zoomedSourceLineHeight")] = QFontMetricsF(tab->sourceView()->font()).height();
}

// Printing is in points, whatever the screen: "As in Visual" is the text
// font's size.
void TestScreenPoints::printSizesStayInPoints()
{
    QCOMPARE(print::TextSizes::visualBody(), 9 * 1.15);
    QCOMPARE(print::TextSizes::visualCode(), 9.0);
}

// The run at 72 dpi measures what the run at 96 dpi recorded.
void TestScreenPoints::matchesTheRunAt96Dpi()
{
    const QString path = qEnvironmentVariable("VN_SCREEN_POINTS_RECORD");
    if (path.isEmpty())
        QSKIP("VN_SCREEN_POINTS_RECORD not set");
    QFile file(path);
    if (qRound(screenDpi()) != 72) {
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(m_measured).toJson());
        return;
    }
    QVERIFY2(file.open(QIODevice::ReadOnly), "the run at 96 dpi records first (ctest: screen_points)");
    const QJsonObject recorded = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(recorded.keys(), m_measured.keys());
    for (const QString &key : recorded.keys()) {
        if (!qFuzzyCompare(recorded[key].toDouble(), m_measured[key].toDouble()))
            QFAIL(qPrintable(QStringLiteral("%1: %2 at 96 dpi, %3 here").arg(key).arg(recorded[key].toDouble())
                                 .arg(m_measured[key].toDouble())));
    }
}

QTEST_MAIN(TestScreenPoints)
#include "test_screen_points.moc"
