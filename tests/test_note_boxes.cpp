// Note boxes (GitHub's `> [!NOTE]`) and foldable sections (`<details>`) in
// the Visual view, in one column and in several, and on paper. Set
// VN_SCREENSHOT_DIR=<dir> to save renderings in light and dark.
#include "DocumentTab.h"
#include "Settings.h"
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "editor/FindBar.h"
#include "markdown/BlockRenderer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"
#include "print/MarkdownPrint.h"
#include "print/PrintLayout.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QLineEdit>
#include <QPainter>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>

#include <cmath>

using namespace vn;
using namespace vn::print;

namespace {

class Probe : public VisualView
{
public:
    using VisualView::VisualView;
    using VisualView::rowCount;
    using VisualView::lineBounds;
    using VisualView::textLeft;
    int rowIndexOf(int line) const { return rowOfLine(line); }
    const RenderedBlock *blockOfLine(int line) { return renderedBlockOfLine(line); }
    bool rendersLine(int line) const { return row(rowOfLine(line)).rendered; }
    qreal heightOfLines(int first, int last)
    {
        qreal top = 0;
        qreal bottom = 0;
        qreal end = 0;
        return lineBounds(first, &top, &bottom) && lineBounds(last, &end, &bottom) ? bottom - top : -1;
    }
    bool rowsConsistent() const
    {
        int next = 0;
        for (int i = 0; i < rowCount(); ++i) {
            if (row(i).firstLine != next)
                return false;
            next = row(i).lastLine + 1;
        }
        return next == document()->blockCount();
    }
};

const QString nested = QStringLiteral("Before.\n"                         // 0
                                      "\n"
                                      "<details>\n"                       // 2
                                      "<summary>Outer</summary>\n"
                                      "\n"
                                      "Outer text.\n"                     // 5
                                      "\n"
                                      "## Inside\n"                       // 7
                                      "\n"
                                      "<details open>\n"                  // 9
                                      "<summary>Inner</summary>\n"
                                      "\n"
                                      "- item one\n"                      // 12
                                      "- item two\n"
                                      "\n"
                                      "| a | b |\n"                       // 15
                                      "|---|---|\n"
                                      "| 1 | 2 |\n"
                                      "\n"
                                      "```\n"                             // 19
                                      "needle\n"
                                      "```\n"
                                      "\n"
                                      "</details>\n"                      // 23
                                      "\n"
                                      "</details>\n"                      // 25
                                      "\n"
                                      "After.\n");                        // 27

} // namespace

class TestNoteBoxes : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { theme::apply(*qApp); }
    void init();
    void cleanup();

    void notesShowAsBoxes_data();
    void notesShowAsBoxes();
    void otherQuotesStayQuotes();
    void notesAreEditedInPlace();
    void notesSelectWithTheirLabel();
    void notesBreakBetweenLinesInColumns();
    void noteColoursAreReadable();

    void sectionsStartAsTheSourceSays();
    void clicksOpenAndClose_data();
    void clicksOpenAndClose();
    void enterOpensAndCloses();
    void doubleClickOpensTheSource();
    void caretsAndJumpsOpenSections();
    void findOpensSections();
    void arrowsPassClosedSections();
    void sectionsKeepTheirStateThroughEdits();
    void sectionsAllInOneBlock();
    void unclosedSectionsHideNothing();
    void foldsWithHeadingsAndCollapseAll();
    void copiedTabKeepsItsSections();
    void longSectionsAreTypedAfterQuickly();

    void paperShowsBoxesAndOpenSections();
    void screenshots();

private:
    void show(const QString &text, int position = 0);
    void columns(int width = 1100, int height = 420);
    void caretTo(int line, int column = 0);
    // Where the first letter of `word`, shown in the block at `line`, is in
    // the viewport (in one column).
    QPoint pointOf(int line, const QString &word);
    QPoint summaryPoint(int line) { return m_view->foldSpotRect(line).center(); }
    void doubleClick(const QPoint &at)
    {
        QTest::mouseDClick(m_view->viewport(), Qt::LeftButton, {}, at);
        // (Else the moves of later tests would be drags.)
        QTest::mouseRelease(m_view->viewport(), Qt::LeftButton, {}, at);
    }
    QString text() const { return m_doc->toPlainText(); }

    QTextDocument *m_doc = nullptr;
    MarkdownModel *m_model = nullptr;
    Probe *m_view = nullptr;
};

void TestNoteBoxes::init()
{
    m_doc = new QTextDocument;
    m_doc->setDocumentLayout(new DocumentLayout(m_doc));
    m_model = new MarkdownModel(m_doc);
    m_view = new Probe(m_model);
    m_view->setMarkdownEditing(true);
    m_view->resize(760, 700);
    m_view->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_view));
    m_view->activateWindow();
    m_view->setFocus();
    QVERIFY(QTest::qWaitForWindowActive(m_view));
}

void TestNoteBoxes::cleanup()
{
    delete m_view;
    delete m_doc;
}

void TestNoteBoxes::show(const QString &text, int position)
{
    m_doc->setPlainText(text);
    m_doc->clearUndoRedoStacks();
    m_doc->setModified(false);
    m_view->documentReset();
    m_model->flush();
    QTextCursor c(m_doc);
    c.setPosition(position);
    m_view->setTextCursor(c);
    m_view->grab();
}

void TestNoteBoxes::columns(int width, int height)
{
    m_view->resize(width, height);
    m_view->setReadChars(50);
    m_view->setReadMode(true);
    m_view->grab();
    QVERIFY(m_view->showsReadColumns());
}

void TestNoteBoxes::caretTo(int line, int column)
{
    QTextCursor c(m_doc->findBlockByNumber(line));
    c.setPosition(c.position() + column);
    m_view->setTextCursor(c);
    m_view->grab();
}

QPoint TestNoteBoxes::pointOf(int line, const QString &word)
{
    qreal top = 0;
    qreal bottom = 0;
    const RenderedBlock *block = m_view->blockOfLine(line);
    const int at = int(m_view->renderedTextAt(line).indexOf(word));
    if (!block || at < 0 || !m_view->lineBounds(line, &top, &bottom))
        return {};
    return (QPointF(m_view->textLeft() + 1, top) + block->caretRect(at)->center()).toPoint();
}

void TestNoteBoxes::notesShowAsBoxes_data()
{
    QTest::addColumn<QString>("type");
    QTest::addColumn<int>("kind");
    QTest::newRow("note") << "NOTE" << 1;
    QTest::newRow("tip") << "tip" << 2;
    QTest::newRow("important") << "Important" << 3;
    QTest::newRow("warning") << "WARNING" << 4;
    QTest::newRow("caution") << "CAUTION" << 5;
}

void TestNoteBoxes::notesShowAsBoxes()
{
    QFETCH(QString, type);
    QFETCH(int, kind);
    const QString source = QStringLiteral("> [!%1]\n> Text with `code`.\n>\n> - a\n>   - b\n\nAfter.\n").arg(type);
    show(source, int(source.size()));
    QCOMPARE(m_view->renderedTextAt(0), QStringLiteral("Text with code.\na\nb"));
    const RenderedBlock *block = m_view->blockOfLine(0);
    QVERIFY(block);
    // The tint, the line at the left, and the label's line above the text.
    QImage image(400, qCeil(block->height()) + 4, QImage::Format_ARGB32_Premultiplied);
    image.fill(theme::color(theme::Role::editor));
    {
        QPainter painter(&image);
        block->paint(painter, QPointF(0, 0), 400, {});
    }
    QCOMPARE(image.pixelColor(1, 20).rgb(), theme::noteColor(kind).rgb());
    QCOMPARE(image.pixelColor(395, 20).rgb(), theme::noteBackground(kind).rgb());
    QVERIFY(theme::noteBackground(kind) != theme::color(theme::Role::editor));
    const auto caret = block->caretRect(0);
    QVERIFY(caret && caret->top() > caret->height());
    // Showing it changes nothing.
    QCOMPARE(text(), source);
    QVERIFY(!m_doc->isUndoAvailable());
}

void TestNoteBoxes::otherQuotesStayQuotes()
{
    show(QStringLiteral("> [!NOTE] text\n\n> [!FOO]\n> text\n\n> [!NOTE]\n"));
    QCOMPARE(m_view->renderedTextAt(0), QStringLiteral("[!NOTE] text"));
    QCOMPARE(m_view->renderedTextAt(5), QStringLiteral("[!NOTE]"));
    QVERIFY(m_view->renderedTextAt(2).startsWith(QStringLiteral("[!FOO]")));
}

void TestNoteBoxes::notesAreEditedInPlace()
{
    const QString source = QStringLiteral("> [!NOTE]\n> NOTE that notes [link](https://example.com) here.\n>\n> Second.\n\nEnd\n");
    for (const bool inColumns : {false, true}) {
        show(source);
        if (inColumns)
            columns();
        // The caret before the first letter: the label's N is not taken for it.
        const int first = int(source.indexOf(QStringLiteral("NOTE that")));
        QTextCursor c(m_doc);
        c.setPosition(first);
        m_view->setTextCursor(c);
        QTest::keyClicks(m_view, QStringLiteral("My "));
        QCOMPARE(m_doc->findBlockByNumber(1).text(), QStringLiteral("> My NOTE that notes [link](https://example.com) here."));
        QCOMPARE(m_doc->findBlockByNumber(0).text(), QStringLiteral("> [!NOTE]"));
        QTest::keyClick(m_view, Qt::Key_Backspace);
        QTest::keyClick(m_view, Qt::Key_Backspace);
        QTest::keyClick(m_view, Qt::Key_Backspace);
        QCOMPARE(text(), source);
        QVERIFY(!m_view->isBlockOpen());
        // A click puts it where it was clicked.
        const int second = int(source.indexOf(QStringLiteral("Second")));
        const QPoint at = inColumns ? m_view->caretViewRect(second + 3).center().toPoint() : pointOf(0, QStringLiteral("ond."));
        QVERIFY(!at.isNull());
        QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, at);
        QCOMPARE(m_view->textCursor().position(), second + 3);
        // Enter: a new paragraph of the box.
        QTest::keyClick(m_view, Qt::Key_End);
        QTest::keyClick(m_view, Qt::Key_Return);
        QTest::keyClicks(m_view, QStringLiteral("Third"));
        m_model->flush();
        QCOMPARE(m_view->renderedTextAt(0), QStringLiteral("NOTE that notes link here.\nSecond.\nThird"));
        QVERIFY(text().contains(QStringLiteral("> Second.\n>\n> Third")));
        // Back over the first letter's start: joined in the source, as a quote is.
        c = QTextCursor(m_doc);
        c.setPosition(first);
        m_view->setTextCursor(c);
        QVERIFY(!m_view->isBlockOpen());
        QTest::keyClick(m_view, Qt::Key_Backspace);
        QVERIFY(m_view->isBlockOpen());
        m_view->setReadMode(false);
    }
    // A double click opens it as source, its label line too.
    show(source, int(source.size()));
    doubleClick(pointOf(0, QStringLiteral("notes")));
    QVERIFY(m_view->isBlockOpen());
    QVERIFY(!m_view->rendersLine(0) && !m_view->rendersLine(1));
}

void TestNoteBoxes::notesSelectWithTheirLabel()
{
    const QString source = QStringLiteral("Before.\n\n> [!TIP]\n> Tip text.\n");
    show(source);
    m_view->clearFocus();
    // (Left of the box's text: the label's icon and name, shaded or not.)
    const auto shaded = [&] {
        const QImage image = m_view->viewport()->grab().toImage();
        const QRgb color = theme::color(theme::Role::selection).rgb();
        const int text = pointOf(2, QStringLiteral("Tip text")).y() - 8;
        int above = 0;
        for (int y = qMax(0, text - 26); y < text - 2; ++y) {
            for (int x = 0; x < image.width(); ++x)
                above += image.pixel(x, y) == color;
        }
        return above > 40;
    };
    QTextCursor c(m_doc);
    c.setPosition(int(source.indexOf(QStringLiteral("Tip text"))));
    c.setPosition(int(source.size()) - 1, QTextCursor::KeepAnchor);
    m_view->setTextCursor(c);
    QVERIFY(!shaded());
    c.setPosition(0);
    c.setPosition(int(source.size()) - 1, QTextCursor::KeepAnchor);
    m_view->setTextCursor(c);
    QVERIFY(shaded());
    // What is copied is the source.
    m_view->copy();
    QCOMPARE(QApplication::clipboard()->text(), source.chopped(1));
}

void TestNoteBoxes::notesBreakBetweenLinesInColumns()
{
    QString source = QStringLiteral("> [!IMPORTANT]\n> ");
    for (int i = 0; i < 260; ++i)
        source += QStringLiteral("word%1 ").arg(i);
    source += QStringLiteral("\n\nAfter.\n");
    show(source);
    columns(1100, 420);
    // The one box is in the first column and goes on in the second.
    const md::Screen &screen = m_view->readScreen();
    QVERIFY(screen.columns.size() >= 2);
    QCOMPARE(screen.columns[0].segments.front().row, 0);
    QCOMPARE(screen.columns[1].segments.front().row, 0);
    const RenderedBlock *block = m_view->blockOfLine(0);
    // The label stays with the first lines: no place to break between them.
    QVERIFY(block->breaks().cuts.first() > block->caretRect(0)->bottom());
}

void TestNoteBoxes::noteColoursAreReadable()
{
    const auto luminance = [](const QColor &c) {
        const auto part = [](qreal v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * part(c.redF()) + 0.7152 * part(c.greenF()) + 0.0722 * part(c.blueF());
    };
    const QString id = theme::currentThemeId();
    const auto restore = qScopeGuard([&] { Settings::instance().resetColorOverride(id, QStringLiteral("editor")); });
    for (const QColor &editor : {QColor(Qt::white), QColor(0x1e1e1e), QColor(Qt::black), QColor(0x808080)}) {
        Settings::instance().setColorOverride(id, QStringLiteral("editor"), editor);
        for (int kind = 1; kind <= 5; ++kind) {
            qreal a = luminance(theme::noteColor(kind)) + 0.05;
            qreal b = luminance(theme::noteBackground(kind)) + 0.05;
            if (a < b)
                std::swap(a, b);
            QVERIFY2(a / b >= 4.5, qPrintable(QStringLiteral("%1 on %2: %3").arg(kind).arg(editor.name()).arg(a / b)));
        }
    }
}

void TestNoteBoxes::sectionsStartAsTheSourceSays()
{
    show(nested);
    QVERIFY(m_view->isFolded(2));
    QCOMPARE(m_view->renderedTextAt(2), QStringLiteral("Outer"));
    // One row for all of it, no higher than its summary.
    QCOMPARE(m_view->rowIndexOf(2), m_view->rowIndexOf(25));
    QVERIFY(m_view->rowIndexOf(27) > m_view->rowIndexOf(25));
    QVERIFY(m_view->rowsConsistent());
    QVERIFY(m_view->blockOfLine(2)->height() < 1.5 * m_view->blockOfLine(0)->height());
    // The one inside starts open, once the outer one is.
    QVERIFY(m_view->setFolded(2, false));
    m_view->grab();
    QVERIFY(!m_view->isFolded(9));
    QCOMPARE(m_view->renderedTextAt(12), QStringLiteral("item one\nitem two"));
    QCOMPARE(m_view->renderedTextAt(5), QStringLiteral("Outer text."));
    // Its end tag takes no room.
    QVERIFY(m_view->rendersLine(23));
    QCOMPARE(m_view->renderedTextAt(23), QString());
    // Not a change of the file, nor an undo step.
    QCOMPARE(text(), nested);
    QVERIFY(!m_doc->isModified() && !m_doc->isUndoAvailable());
}

void TestNoteBoxes::clicksOpenAndClose_data()
{
    QTest::addColumn<bool>("locked");
    QTest::addColumn<bool>("inColumns");
    QTest::newRow("editable") << false << false;
    QTest::newRow("view only") << true << false;
    QTest::newRow("editable, columns") << false << true;
    QTest::newRow("view only, columns") << true << true;
}

void TestNoteBoxes::clicksOpenAndClose()
{
    QFETCH(bool, locked);
    QFETCH(bool, inColumns);
    show(nested);
    m_view->setReadOnly(locked);
    if (inColumns)
        columns();
    m_view->grab();
    QTest::mouseMove(m_view->viewport(), QPoint(1, 1)); // (A move to the same place is none.)
    QTest::mouseMove(m_view->viewport(), summaryPoint(2));
    QCOMPARE(m_view->viewport()->cursor().shape(), Qt::PointingHandCursor);
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(2));
    QVERIFY(!m_view->isFolded(2));
    m_view->grab();
    QCOMPARE(m_view->renderedTextAt(5), QStringLiteral("Outer text."));
    // The inner one, closed and left so while the outer one is closed and opened.
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(9));
    QVERIFY(m_view->isFolded(9));
    m_view->grab();
    // Closing takes the caret out of it, wherever it was.
    caretTo(5, 3);
    QVERIFY(!m_view->isFolded(2));
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(2));
    m_view->grab();
    QVERIFY(m_view->isFolded(2));
    QVERIFY(m_view->rowsConsistent());
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(2));
    QVERIFY(!m_view->isFolded(2));
    QVERIFY(m_view->isFolded(9));
    QCOMPARE(text(), nested);
    QVERIFY(!m_doc->isUndoAvailable());
}

void TestNoteBoxes::enterOpensAndCloses()
{
    for (const bool locked : {false, true}) {
        for (const bool inColumns : {false, true}) {
            show(nested);
            m_view->setReadOnly(locked);
            if (inColumns)
                columns();
            caretTo(3, 11); // In "Outer".
            QVERIFY(m_view->isFolded(2));
            QTest::keyClick(m_view, Qt::Key_Return);
            m_view->grab();
            QVERIFY(!m_view->isFolded(2));
            QTest::keyClick(m_view, Qt::Key_Enter, Qt::KeypadModifier);
            m_view->grab();
            QVERIFY(m_view->isFolded(2));
            QCOMPARE(text(), nested);
            m_view->setReadMode(false);
            m_view->setReadOnly(false);
        }
    }
}

void TestNoteBoxes::doubleClickOpensTheSource()
{
    show(nested);
    const QPoint at = pointOf(2, QStringLiteral("ter"));
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, at);
    doubleClick(at);
    m_view->grab();
    QVERIFY(m_view->isBlockOpen());
    QVERIFY(!m_view->rendersLine(2));
    QCOMPARE(m_view->textCursor().blockNumber(), 3);
    // Its text changed, it is closed as it was.
    QTest::keyClicks(m_view, QStringLiteral("x"));
    QVERIFY(m_doc->findBlockByNumber(3).text().contains(u'x'));
    m_model->flush();
    caretTo(0);
    QVERIFY(m_view->isFolded(2));
    QVERIFY(m_view->renderedTextAt(2).contains(u'x'));
    // In a locked view a double click is two clicks at most, no source.
    show(nested);
    m_view->setReadOnly(true);
    m_view->grab();
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(2));
    doubleClick(summaryPoint(2));
    QVERIFY(!m_view->isBlockOpen());
    QVERIFY(!m_view->isFolded(2));
}

void TestNoteBoxes::caretsAndJumpsOpenSections()
{
    show(nested);
    caretTo(5, 2);
    QVERIFY(!m_view->isFolded(2));
    // A jump (the outline, a link to a heading, go to line), without the focus.
    show(nested);
    m_view->clearFocus();
    m_view->setTextCursor(QTextCursor(m_doc->findBlockByNumber(7)));
    QVERIFY(m_view->isFolded(2));
    m_view->revealCaret();
    QVERIFY(!m_view->isFolded(2));
    // Into both, closed.
    m_view->setTextCursor(QTextCursor(m_doc->findBlockByNumber(0)));
    QVERIFY(m_view->setFolded(9, true));
    QVERIFY(m_view->setFolded(2, true));
    m_view->grab();
    m_view->setTextCursor(QTextCursor(m_doc->findBlockByNumber(20)));
    m_view->revealCaret();
    QVERIFY(!m_view->isFolded(2));
    QVERIFY(!m_view->isFolded(9));
    m_view->grab();
    QCOMPARE(m_view->renderedTextAt(12), QStringLiteral("item one\nitem two"));
}

void TestNoteBoxes::findOpensSections()
{
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("sections.md")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(nested.toUtf8());
    file.close();
    DocumentTab tab;
    QVERIFY(tab.load(file.fileName()));
    tab.setViewMode(DocumentTab::ViewMode::Visual);
    tab.resize(760, 600);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    VisualView *visual = tab.visualView();
    QTRY_VERIFY(visual->isFolded(2));
    // Go to line, before the find bar.
    tab.goToLine(6);
    QVERIFY(!visual->isFolded(2));
    tab.goToLine(1);
    QVERIFY(visual->setFolded(9, true));
    QVERIFY(visual->setFolded(2, true));
    tab.showFind(false);
    FindBar *bar = tab.findBar();
    QVERIFY(bar);
    QTest::keyClicks(bar->findField(), QStringLiteral("needle"));
    QTest::keyClick(bar->findField(), Qt::Key_Return);
    QTRY_VERIFY(!visual->isFolded(2));
    QVERIFY(!visual->isFolded(9));
}

void TestNoteBoxes::arrowsPassClosedSections()
{
    show(nested, 3);
    QTest::keyClick(m_view, Qt::Key_Down);
    QCOMPARE(m_view->textCursor().blockNumber(), 3); // On the summary.
    QTest::keyClick(m_view, Qt::Key_Down);
    QCOMPARE(m_view->textCursor().blockNumber(), 27);
    QVERIFY(m_view->isFolded(2));
    QTest::keyClick(m_view, Qt::Key_Home);
    QTest::keyClick(m_view, Qt::Key_Left);
    QCOMPARE(m_view->textCursor().blockNumber(), 3); // At its end.
    QVERIFY(m_view->isFolded(2));
    QTest::keyClick(m_view, Qt::Key_Right);
    QCOMPARE(m_view->textCursor().blockNumber(), 27);
    // Open, the arrows go through it and never stop on an end tag.
    m_view->setFolded(2, false);
    caretTo(0);
    QList<int> lines;
    while (m_view->textCursor().blockNumber() < 27 && lines.size() < 40) {
        QTest::keyClick(m_view, Qt::Key_Down);
        lines.append(m_view->textCursor().blockNumber());
    }
    QVERIFY(lines.contains(5) && lines.contains(10) && lines.contains(12));
    QVERIFY(!lines.contains(23) && !lines.contains(25));
    QCOMPARE(lines.last(), 27);
    QTest::keyClick(m_view, Qt::Key_Up);
    QVERIFY(m_view->textCursor().blockNumber() < 23);
}

void TestNoteBoxes::sectionsKeepTheirStateThroughEdits()
{
    show(nested);
    QVERIFY(m_view->setFolded(2, false));
    // Text before it, parsed again: still open, where it is now.
    caretTo(0, 7);
    QTest::keyClick(m_view, Qt::Key_Return);
    QTest::keyClicks(m_view, QStringLiteral("More"));
    m_model->flush();
    m_view->grab();
    const int line = m_doc->find(QStringLiteral("<details>")).blockNumber();
    QVERIFY(line > 2);
    QVERIFY(!m_view->isFolded(line));
    QVERIFY(m_view->setFolded(line, true));
    m_view->grab();
    QTest::keyClicks(m_view, QStringLiteral(" text"));
    m_view->grab();
    QVERIFY(m_view->rowsConsistent());
    m_model->flush();
    m_view->grab();
    QVERIFY(m_view->isFolded(line));
    // Typing under a closed section leaves it closed.
    const int after = m_doc->find(QStringLiteral("After.")).blockNumber();
    caretTo(after - 1);
    QTest::keyClicks(m_view, QStringLiteral("New"));
    QTest::keyClick(m_view, Qt::Key_Return);
    m_view->grab();
    QVERIFY(m_view->isFolded(line));
    m_model->flush();
    m_view->grab();
    QVERIFY(m_view->isFolded(line));
    // "open" written in the source opens it.
    m_view->clearFocus();
    QTextCursor c(m_doc->findBlockByNumber(line));
    c.setPosition(c.position() + 8);
    c.insertText(QStringLiteral(" open"));
    m_model->flush();
    m_view->grab();
    QVERIFY(!m_view->isFolded(line));
    // Its end tag gone, there is no section: all of it shows.
    c = QTextCursor(m_doc->findBlockByNumber(line));
    c.setPosition(c.position() + 8);
    c.setPosition(c.position() + 5, QTextCursor::KeepAnchor);
    c.removeSelectedText();
    m_model->flush();
    m_view->grab();
    QVERIFY(m_view->isFolded(line));
    for (int i = 0; i < 2; ++i) {
        c = m_doc->find(QStringLiteral("</details>"));
        c.removeSelectedText();
    }
    m_model->flush();
    m_view->grab();
    QVERIFY(!m_view->isFolded(line));
    QVERIFY(m_view->renderedTextAt(m_doc->find(QStringLiteral("Outer text")).blockNumber()).contains(QStringLiteral("Outer text")));
}

void TestNoteBoxes::sectionsAllInOneBlock()
{
    const QString source = QStringLiteral("Text\n\n<details><summary>All</summary>\nraw <b>body</b>\n</details>\n\nEnd\n");
    show(source);
    QVERIFY(m_view->isFolded(2));
    QCOMPARE(m_view->renderedTextAt(2), QStringLiteral("All"));
    const qreal closed = m_view->blockOfLine(2)->height();
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(2));
    m_view->grab();
    QVERIFY(!m_view->isFolded(2));
    QVERIFY(m_view->renderedTextAt(3).contains(QStringLiteral("raw body")));
    const int body = m_doc->find(QStringLiteral("raw")).blockNumber();
    // (Its lines may be a block of their own.)
    QVERIFY(m_view->heightOfLines(2, body) > closed);
    QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, summaryPoint(2));
    m_view->grab();
    QVERIFY(m_view->isFolded(2));
    // The caret into the text after the summary.
    const QString one = QStringLiteral("<details><summary>One</summary>line of text</details>\n\nEnd\n");
    show(one, int(one.size()));
    QVERIFY(m_view->isFolded(0));
    QCOMPARE(m_view->renderedTextAt(0), QStringLiteral("One"));
    caretTo(0, 40);
    QVERIFY(!m_view->isFolded(0));
    QVERIFY(m_view->renderedTextAt(0).contains(QStringLiteral("line of text")));
}

void TestNoteBoxes::unclosedSectionsHideNothing()
{
    show(QStringLiteral("<details>\n<summary>Never closed</summary>\n\nBody\n\nMore\n"));
    QCOMPARE(m_view->foldCount(), 0);
    QCOMPARE(m_view->renderedTextAt(3), QStringLiteral("Body"));
    QVERIFY(m_view->renderedTextAt(0).contains(QStringLiteral("Never closed")));
    QVERIFY(!m_view->setFolded(0, true));
    // No summary to click on: shown.
    show(QStringLiteral("<details>\n\nBody\n\n</details>\n"));
    QCOMPARE(m_view->foldCount(), 0);
    QCOMPARE(m_view->renderedTextAt(2), QStringLiteral("Body"));
}

void TestNoteBoxes::foldsWithHeadingsAndCollapseAll()
{
    show(QStringLiteral("# Top\n\n") + nested);
    // Folding the heading over it, and opening: closed as it was.
    QVERIFY(m_view->setFolded(0, true));
    m_view->grab();
    QCOMPARE(m_view->foldHintAt(0),
             QStringLiteral("· 3 paragraphs, 2 foldable sections, 1 heading, 1 list, 1 table, 1 code block hidden"));
    QVERIFY(m_view->setFolded(0, false));
    m_view->grab();
    QVERIFY(m_view->isFolded(4));
    m_view->expandAll();
    m_view->grab();
    QVERIFY(!m_view->isFolded(4));
    m_view->collapseAllBlocks();
    m_view->grab();
    QVERIFY(m_view->isFolded(4));
    QVERIFY(m_view->isFolded(11));
    m_view->expandAll();
    QCOMPARE(m_view->foldCount(), 0);
}

void TestNoteBoxes::copiedTabKeepsItsSections()
{
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("sections.md")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(nested.toUtf8());
    file.close();
    DocumentTab tab;
    QVERIFY(tab.load(file.fileName()));
    tab.setViewMode(DocumentTab::ViewMode::Visual);
    tab.resize(760, 600);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    QTRY_VERIFY(tab.visualView()->isFolded(2));
    QVERIFY(tab.visualView()->setFolded(2, false));
    QVERIFY(tab.visualView()->setFolded(9, true));
    std::unique_ptr<DocumentTab> copy(tab.openAnotherView());
    copy->resize(760, 600);
    copy->show();
    QVERIFY(QTest::qWaitForWindowExposed(copy.get()));
    copy->visualView()->grab();
    QVERIFY(!copy->visualView()->isFolded(2));
    QVERIFY(copy->visualView()->isFolded(9));
}

void TestNoteBoxes::longSectionsAreTypedAfterQuickly()
{
    // Rows of a document with closed sections are patched, not all made
    // again, as text elsewhere is typed (see patchRows).
    QString source = nested + u'\n';
    for (int i = 0; i < 300; ++i)
        source += QStringLiteral("Paragraph %1.\n\n").arg(i);
    show(source);
    caretTo(m_doc->find(QStringLiteral("Paragraph 5.")).blockNumber(), 3);
    QVERIFY(m_view->isFolded(2));
    QTest::keyClicks(m_view, QStringLiteral("xy"));
    QVERIFY(m_view->lastEditPatchedRows());
    QVERIFY(m_view->rowsConsistent());
    QVERIFY(m_view->isFolded(2));
}

void TestNoteBoxes::paperShowsBoxesAndOpenSections()
{
    const QString source = QStringLiteral("> [!WARNING]\n> Mind this.\n\n") + nested;
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::Letter);
    MarkdownSource pages(source, MarkdownSource::Options());
    pages.paginate(setup.contentRect().size());
    QCOMPARE(pages.pageCount(), 1);
    QSet<int> lines;
    for (const MarkdownSource::Placed &p : pages.pageContents(0)) {
        if (p.height > 0)
            lines.insert(p.firstLine);
        if (p.firstLine == 5 || p.firstLine == 12)
            QCOMPARE(p.kind, md::RowKind::Heading); // Stays with its text.
    }
    // Both summaries and what is in them, whatever is closed in the source.
    for (const int line : {0, 3, 5, 8, 10, 12, 15, 18, 22, 30})
        QVERIFY2(lines.contains(line), qPrintable(QString::number(line)));
    const QImage page = renderPage(setup, {}, pages, 0, 1700);
    // The box has a line on its right too: seen without the tint.
    for (const MarkdownSource::Placed &p : pages.pageContents(0)) {
        if (p.firstLine != 0)
            continue;
        const qreal scale = 1700 / setup.paperSize().width();
        const QRectF content = setup.contentRect();
        const int right = qRound((content.left() + pages.columnWidth()) * scale);
        const int y = qRound((content.top() + p.top + p.height / 3) * scale);
        int darkest = 255;
        for (int x = right - 6; x <= right + 2; ++x)
            darkest = qMin(darkest, qGray(page.pixel(x, y)));
        QVERIFY2(darkest < 170, qPrintable(QString::number(darkest)));
    }
    if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty())
        QVERIFY(page.save(QDir(dir).filePath(QStringLiteral("print.png"))));
}

void TestNoteBoxes::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR not set");
    QVERIFY(QDir().mkpath(dir));
    const auto save = [&](const QString &name) {
        m_view->grab();
        QVERIFY(m_view->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
    };
    const QString boxes = QStringLiteral(
        "## Before you start\n\n"
        "> [!NOTE]\n> The first run downloads the fonts. It takes about a minute, and needs the network only once.\n\n"
        "> [!TIP]\n> Press `Ctrl+K` to jump to a [heading](#more).\n>\n> - lists work\n>   - nested too\n>\n> ```\n> make test\n> ```\n\n"
        "> [!IMPORTANT]\n> Save before you update.\n\n> [!WARNING]\n> Files over 50 MB open read-only.\n\n"
        "> [!CAUTION]\n> Deleting a folder here deletes it on disk.\n\n> An ordinary quote, for comparison.\n\n"
        "<details>\n<summary>Advanced options</summary>\n\nHidden.\n\n</details>\n\n"
        "<details open>\n<summary>What is <em>in</em> a release</summary>\n\nA list and a table:\n\n- the program\n- its fonts\n\n"
        "| File | Size |\n|---|---:|\n| app | 40 MB |\n\n<details>\n<summary>Older releases</summary>\n\nHidden.\n\n</details>\n\n</details>\n\n"
        "The end.\n\n");
    const QString themeId = theme::currentThemeId();
    const QList<std::pair<const char *, QColor>> dark = {
        {"editor", QColor(0x1e1e1e)}, {"text", QColor(0xd4d4d4)}, {"mutedText", QColor(0x9d9d9d)},
        {"surface", QColor(0x252526)}, {"codeBlock", QColor(0x2a2a2a)}, {"divider", QColor(0x454545)},
        {"activeBlock", QColor(0x2a2d2e)}, {"button", QColor(0x333333)}, {"buttonHover", QColor(0x3e3e3e)},
    };
    for (const bool inDark : {false, true}) {
        if (inDark) {
            const theme::UpdateBlocker blocker;
            for (const auto &[role, color] : dark)
                Settings::instance().setColorOverride(themeId, QString::fromLatin1(role), color);
        }
        const QString suffix = inDark ? QStringLiteral("-dark") : QStringLiteral("-light");
        m_view->setReadMode(false);
        m_view->setReadOnly(false);
        m_view->resize(760, 1240);
        show(boxes, int(boxes.size()));
        save(QStringLiteral("scroll") + suffix);
        QTextCursor c(m_doc);
        c.setPosition(4);
        c.setPosition(int(boxes.indexOf(QStringLiteral("nested"))), QTextCursor::KeepAnchor);
        m_view->setTextCursor(c);
        save(QStringLiteral("selected") + suffix);
        m_view->setReadOnly(true);
        show(boxes);
        columns(1200, 620);
        save(QStringLiteral("columns") + suffix);
    }
    const theme::UpdateBlocker blocker;
    for (const auto &[role, color] : dark)
        Settings::instance().resetColorOverride(themeId, QString::fromLatin1(role));
}

// Keep tests away from the user's settings file.
static void useTestSettings()
{
    static QTemporaryDir dir;
    vn::Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}
Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

QTEST_MAIN(TestNoteBoxes)
#include "test_note_boxes.moc"
