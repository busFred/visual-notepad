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
    void quotesAreReadable();
    void linksInABoxOpen();
    void findInsideABox();
    void picturesInABoxAndInASection();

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
    void openSectionsAreMovedIn_data();
    void openSectionsAreMovedIn();
    void movedInRowsAreLaidOutAgain();
    void textTypedInASectionIsMovedIn();
    void unclosedSectionsHideNothing();
    void foldsWithHeadingsAndCollapseAll();
    void copiedTabKeepsItsSections();
    void longSectionsAreTypedAfterQuickly();

    void paperShowsBoxesAndOpenSections();
    void screenshots();

private:
    // A picture file 200 x 100, for documents in `dir`.
    static bool picture(const QTemporaryDir &dir);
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

bool TestNoteBoxes::picture(const QTemporaryDir &dir)
{
    QImage image(200, 100, QImage::Format_RGB32);
    image.fill(QColor(0xc02020));
    return image.save(dir.filePath(QStringLiteral("red.png")));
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

// As WCAG measures it.
static qreal contrast(const QColor &a, const QColor &b)
{
    const auto luminance = [](const QColor &c) {
        const auto part = [](qreal v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * part(c.redF()) + 0.7152 * part(c.greenF()) + 0.0722 * part(c.blueF()) + 0.05;
    };
    return qMax(luminance(a), luminance(b)) / qMin(luminance(a), luminance(b));
}

void TestNoteBoxes::noteColoursAreReadable()
{
    const QString id = theme::currentThemeId();
    const auto restore = qScopeGuard([&] { Settings::instance().resetColorOverride(id, QStringLiteral("editor")); });
    for (const QColor &editor : {QColor(Qt::white), QColor(0x1e1e1e), QColor(Qt::black), QColor(0x808080)}) {
        Settings::instance().setColorOverride(id, QStringLiteral("editor"), editor);
        for (int kind = 1; kind <= 5; ++kind) {
            const qreal found = contrast(theme::noteColor(kind), theme::noteBackground(kind));
            QVERIFY2(found >= 4.5, qPrintable(QStringLiteral("%1 on %2: %3").arg(kind).arg(editor.name()).arg(found)));
        }
    }
}

void TestNoteBoxes::quotesAreReadable()
{
    const QString id = theme::currentThemeId();
    const auto restore = qScopeGuard([&] {
        Settings::instance().resetColorOverride(id, QStringLiteral("editor"));
        Settings::instance().resetColorOverride(id, QStringLiteral("mutedText"));
        Settings::instance().resetColorOverride(id, QStringLiteral("text"));
    });
    // The colour of a quote: the one its letters have most of, but for the paper.
    show(QStringLiteral("> \u2588\u2588\u2588\u2588\u2588\u2588\n\nEnd\n"), 10);
    m_view->clearFocus();
    const auto shown = [&] {
        m_view->grab();
        const QImage image = m_view->viewport()->grab().toImage();
        return image.pixelColor(pointOf(0, QStringLiteral("\u2588\u2588\u2588")));
    };
    // Light colours: the grey it always had, in each theme.
    QCOMPARE(shown().name(), QStringLiteral("#555555"));
    for (const theme::ThemeInfo &info : theme::themes())
        QVERIFY(contrast(QColor(0x555555), theme::defaultColor(info.id, theme::Role::editor)) >= 4.5);
    // Dark ones: the muted text, as it is if it can be read there.
    Settings::instance().setColorOverride(id, QStringLiteral("editor"), QColor(0x1e1e1e));
    Settings::instance().setColorOverride(id, QStringLiteral("text"), QColor(0xd4d4d4));
    for (const QColor &muted : {QColor(0x9d9d9d), QColor(0x606060), QColor(0x1e1e1e)}) {
        Settings::instance().setColorOverride(id, QStringLiteral("mutedText"), muted);
        const QColor quote = shown();
        const qreal found = contrast(quote, QColor(0x1e1e1e));
        QVERIFY2(found >= 4.5, qPrintable(quote.name() + u' ' + QString::number(found)));
        if (muted == QColor(0x9d9d9d))
            QCOMPARE(quote, muted);
        QVERIFY(contrast(theme::documentGrey(QColor(0x444444)), QColor(0x1e1e1e)) >= 4.5); // Footnotes.
    }
}

void TestNoteBoxes::linksInABoxOpen()
{
    const QString source = QStringLiteral("> [!TIP]\n> See [the page](https://example.com/a) now.\n\n"
                                          "<details open>\n<summary>More</summary>\n\nAlso [this](https://example.com/b).\n\n</details>\n");
    QSignalSpy links(m_view, &VisualView::linkActivated);
    for (const bool inColumns : {false, true}) {
        show(source);
        if (inColumns)
            columns();
        const auto click = [&](int line, const QString &word) {
            links.clear();
            const QPoint at = inColumns ? m_view->caretViewRect(int(source.indexOf(word)) + 1).center().toPoint() + QPoint(2, 0)
                                        : pointOf(line, word.mid(1));
            QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, at);
            return links.isEmpty() ? QString() : links.first().first().toString();
        };
        QCOMPARE(click(0, QStringLiteral("the page")), QStringLiteral("https://example.com/a"));
        QCOMPARE(click(6, QStringLiteral("this")), QStringLiteral("https://example.com/b"));
        QCOMPARE(click(0, QStringLiteral("now")), QString());
        m_view->setReadMode(false);
    }
}

void TestNoteBoxes::findInsideABox()
{
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("box.md")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QString source = QStringLiteral("Before.\n\n> [!NOTE]\n> A note with a needle in it.\n>\n> - and a needle here\n\nAfter.\n");
    file.write(source.toUtf8());
    file.close();
    DocumentTab tab;
    QVERIFY(tab.load(file.fileName()));
    tab.setViewMode(DocumentTab::ViewMode::Visual);
    tab.resize(760, 600);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    tab.showFind(false);
    FindBar *bar = tab.findBar();
    QVERIFY(bar);
    VisualView *visual = tab.visualView();
    const auto marked = [&] {
        // How much of the view has the colour of a found word.
        const QImage image = visual->viewport()->grab().toImage();
        const QRgb color = theme::color(theme::Role::selection).rgb();
        int count = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x)
                count += image.pixel(x, y) == color;
        }
        return count;
    };
    QTest::keyClicks(bar->findField(), QStringLiteral("needle"));
    const int first = int(source.indexOf(QStringLiteral("needle")));
    const int second = int(source.lastIndexOf(QStringLiteral("needle")));
    QTRY_COMPARE(visual->textCursor().selectionStart(), first);
    QVERIFY(marked() > 100);
    QTest::keyClick(bar->findField(), Qt::Key_Return);
    QCOMPARE(visual->textCursor().selectionStart(), second);
    QCOMPARE(visual->textCursor().selectionEnd(), second + 6);
    QVERIFY(marked() > 100);
    // The box stays a box.
    QVERIFY(visual->renderedTextAt(2).startsWith(QStringLiteral("A note with")));
    // The word of the marker, which the label stands for, is found in the source.
    QTest::keyClick(bar->findField(), Qt::Key_A, Qt::ControlModifier);
    QTest::keyClicks(bar->findField(), QStringLiteral("[!NOTE]"));
    QTRY_COMPARE(visual->textCursor().selectionStart(), int(source.indexOf(QStringLiteral("[!NOTE]"))));
}

void TestNoteBoxes::picturesInABoxAndInASection()
{
    QTemporaryDir dir;
    QVERIFY(picture(dir));
    const QString source = QStringLiteral("> [!NOTE]\n> ![in a box](red.png)\n\n<details open>\n<summary>Pictures</summary>\n\n"
                                          "![in a section](red.png)\n\n</details>\n\n![alone](red.png)\n");
    QFile file(dir.filePath(QStringLiteral("pictures.md")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(source.toUtf8());
    file.close();
    DocumentTab tab;
    QVERIFY(tab.load(file.fileName()));
    tab.setViewMode(DocumentTab::ViewMode::Visual);
    tab.setVisualLocked(true); // (A click enlarges then.)
    tab.resize(760, 700);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    auto *visual = static_cast<Probe *>(tab.visualView());
    QList<int> opened;
    visual->setItemHandler([&](const ItemRequest &request) {
        opened.append(request.firstLine);
        return true;
    });
    for (const int line : {0, 6, 10}) {
        const auto figure = [&]() -> QRectF {
            visual->grab();
            const auto figures = visual->figuresAtLine(line);
            return figures.size() == 1 && figures[0].rect.width() > 1 ? figures[0].rect : QRectF();
        };
        QTRY_COMPARE(figure().size(), QSizeF(200, 100));
        qreal top = 0;
        qreal bottom = 0;
        QVERIFY(visual->lineBounds(line, &top, &bottom));
        const QRectF rect = figure().translated(visual->textLeft(), top);
        // Drawn where the view says it is, corner to corner.
        const QImage image = visual->viewport()->grab().toImage();
        const auto red = [&](const QPointF &p) { return image.pixelColor(p.toPoint()).name() == QStringLiteral("#c02020"); };
        QVERIFY2(red(rect.topLeft() + QPointF(3, 3)) && red(rect.bottomRight() - QPointF(3, 3)), qPrintable(QString::number(line)));
        QVERIFY(!red(rect.topLeft() - QPointF(3, 0)) && !red(rect.bottomRight() + QPointF(3, 0)));
        QTest::mouseClick(visual->viewport(), Qt::LeftButton, {}, (rect.bottomLeft() + QPointF(4, -4)).toPoint());
        QCOMPARE(opened.size() ? opened.takeLast() : -1, line);
        QTest::mouseClick(visual->viewport(), Qt::LeftButton, {}, (rect.topLeft() - QPointF(6, -20)).toPoint());
        QCOMPARE(opened.size(), 0);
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

// Everything a section can hold, in a section and in one inside it.
static QString everything()
{
    const auto body = [](const QString &name) {
        QString list;
        for (int i = 0; i < 40; ++i)
            list += QStringLiteral("- %1item%2\n").arg(name).arg(i);
        return QStringLiteral("%1text and some more words, enough of them to go on in a second line of the view.\n\n"
                              "## %1heading\n\n| %1cell | b |\n|---|---|\n| %1low | 2 |\n\n```\n%1code\n```\n\n"
                              "> %1quote\n\n> [!TIP]\n> %1note\n\n$$\nx^2\n$$\n\n")
                   .arg(name)
               + list + u'\n';
    };
    return QStringLiteral("outside\n\n<details open>\n<summary>Onesummary</summary>\n\n") + body(QStringLiteral("one"))
           + QStringLiteral("<details open>\n<summary>Twosummary</summary>\n\n") + body(QStringLiteral("two"))
           + QStringLiteral("</details>\n\nonelast\n\n</details>\n\nafterwards\n");
}

void TestNoteBoxes::openSectionsAreMovedIn_data()
{
    QTest::addColumn<bool>("inColumns");
    QTest::newRow("scroll") << false;
    QTest::newRow("columns") << true;
}

void TestNoteBoxes::openSectionsAreMovedIn()
{
    QFETCH(bool, inColumns);
    const QString source = everything();
    show(source);
    if (inColumns)
        columns(1100, 700);
    const auto lineOf = [&](const QString &word) { return m_doc->find(word).blockNumber(); };
    const qreal step = RenderedBlock::sectionIndent(1);
    QVERIFY(step > 0);
    QCOMPARE(m_view->blockOfLine(0)->indent(), 0.0);
    QCOMPARE(m_view->blockOfLine(lineOf(QStringLiteral("afterwards")))->indent(), 0.0);
    QCOMPARE(m_view->blockOfLine(lineOf(QStringLiteral("Onesummary")) - 1)->indent(), 0.0);
    QCOMPARE(m_view->blockOfLine(lineOf(QStringLiteral("Twosummary")) - 1)->indent(), step);
    QCOMPARE(m_view->blockOfLine(lineOf(QStringLiteral("onelast")))->indent(), step);
    const qreal width = m_view->blockOfLine(0)->contentWidth();
    for (const int depth : {1, 2}) {
        const QString name = depth == 1 ? QStringLiteral("one") : QStringLiteral("two");
        for (const char *what : {"text", "heading", "cell", "low", "code", "quote", "note", "item0", "item39"}) {
            const QString word = name + QLatin1String(what);
            const int at = int(source.indexOf(word)) + 2;
            QTextCursor c(m_doc);
            c.setPosition(at);
            m_view->setTextCursor(c);
            m_view->revealCaret();
            m_view->grab();
            const int line = c.blockNumber();
            const RenderedBlock *block = m_view->blockOfLine(line);
            QVERIFY2(block, qPrintable(word));
            QCOMPARE(block->indent(), depth * step);
            // It fits the column, and starts after the indent.
            QCOMPARE(block->contentWidth(), width);
            QVERIFY(block->caretRect(0)->left() >= depth * step);
            QImage image(qCeil(width), qMax(1, qCeil(block->height())), QImage::Format_RGB32);
            const QColor paper = theme::color(theme::Role::editor);
            image.fill(paper);
            {
                QPainter painter(&image);
                block->paint(painter, {}, width, {});
            }
            int leftmost = image.width();
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < leftmost; ++x) {
                    if (image.pixelColor(x, y) != paper)
                        leftmost = x;
                }
            }
            QVERIFY2(leftmost >= depth * step - 1, qPrintable(word + u' ' + QString::number(leftmost)));
            // A click on a letter puts the caret at it.
            const int row = int(m_view->renderedTextAt(line).indexOf(word));
            QVERIFY(row >= 0);
            const QPoint now = inColumns ? m_view->caretViewRect(at).center().toPoint() : pointOf(line, word.mid(2));
            QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, now);
            QVERIFY2(m_view->textCursor().position() == at,
                     qPrintable(word + u' ' + QString::number(m_view->textCursor().position() - at)));
            QTest::keyClick(m_view, Qt::Key_Escape); // (Of a cell's box.)
        }
        // A cell's place is where its text is.
        const RenderedBlock *table = m_view->blockOfLine(lineOf(name + QStringLiteral("cell")));
        QVERIFY(table->tableGrid());
        QVERIFY(table->tableGrid()->xs.front() >= depth * step - 1 && table->tableGrid()->xs.back() <= width + 1);
        const auto cell = table->tableCellAt(table->caretRect(0)->center());
        QVERIFY(cell && cell->row == 0 && cell->col == 0);
        QVERIFY(!table->tableCellAt(QPointF(depth * step - 4, table->caretRect(0)->center().y())));
        // A formula is in the middle of what is left.
        const int formula = lineOf(name + QStringLiteral("item0")) - 4;
        QTRY_VERIFY((m_view->grab(), !m_view->blockOfLine(formula)->isPending()));
        const RenderedBlock *math = m_view->blockOfLine(formula);
        QCOMPARE(math->indent(), depth * step);
        QVERIFY(math->pictureAt(QPointF((width + depth * step) / 2, math->height() / 2 - 1)));
        QVERIFY(!math->pictureAt(QPointF(depth * step + 1, math->height() / 2 - 1)));
        // Collapsed, its chip is moved in too.
        const int first = lineOf(name + QStringLiteral("cell"));
        caretTo(0);
        QVERIFY(m_view->setFolded(first, true));
        m_view->grab();
        QCOMPARE(m_view->blockOfLine(first)->kind(), RenderedBlock::Kind::Chip);
        QCOMPARE(m_view->blockOfLine(first)->chipRect().left(), depth * step);
        // (From under it, so that it is on screen.)
        m_view->setTextCursor(m_doc->find(name + QStringLiteral("code")));
        m_view->revealCaret();
        m_view->grab();
        QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, m_view->foldSpotRect(first).center());
        QVERIFY(!m_view->isFolded(first));
        m_view->grab();
        // The heading's chevron stands beside it.
        const int heading = lineOf(name + QStringLiteral("heading"));
        caretTo(heading, 5);
        m_view->revealCaret();
        m_view->grab();
        const QRect spot = m_view->foldSpotRect(heading);
        QTest::mouseClick(m_view->viewport(), Qt::LeftButton, {}, spot.center() + QPoint(4, 0));
        QVERIFY(m_view->isFolded(heading));
        m_view->grab();
        QVERIFY(m_view->setFolded(heading, false));
        m_view->grab();
    }
    QCOMPARE(text(), source);
    // A diagram: in the middle of what is left, where its size bar takes it to be.
    show(QStringLiteral("<details open>\n<summary>S</summary>\n\n```mermaid\nflowchart LR\n  A[One] --> B[Two]\n```\n\n</details>\n"));
    const auto drawn = [&] {
        m_view->grab();
        return m_view->figuresAtLine(3).size() == 1;
    };
    QTRY_VERIFY_WITH_TIMEOUT(drawn(), 20000);
    const QRectF figure = m_view->figuresAtLine(3)[0].rect;
    const RenderedBlock *diagram = m_view->blockOfLine(3);
    QCOMPARE(diagram->indent(), step);
    QVERIFY(qAbs(figure.center().x() - (step + diagram->contentWidth()) / 2) < 1);
    QVERIFY(diagram->pictureAt(figure.center()));
    QVERIFY(diagram->pictureAt(figure.topLeft() + QPointF(1, 1)) && !diagram->pictureAt(figure.topLeft() - QPointF(1, -1)));
    // Text in the summary's own block, and sections deep in others.
    m_view->setReadMode(false);
    show(QStringLiteral("<details open><summary>S</summary>bodytext</details>\n\nEnd\n"), 54);
    const RenderedBlock *one = m_view->blockOfLine(0);
    const int body = int(one->renderedText().indexOf(QStringLiteral("bodytext")));
    QCOMPARE(one->caretRect(body)->left(), step);
    QString deep;
    for (int i = 0; i < 8; ++i)
        deep += QStringLiteral("<details open>\n<summary>s</summary>\n\n");
    deep += QStringLiteral("bottom\n\n");
    for (int i = 0; i < 8; ++i)
        deep += QStringLiteral("</details>\n\n");
    show(deep + QStringLiteral("End\n"), int(deep.size()));
    QCOMPARE(m_view->blockOfLine(24)->indent(), RenderedBlock::sectionIndent(8));
    QVERIFY(RenderedBlock::sectionIndent(8) <= 4 * step);
}

void TestNoteBoxes::movedInRowsAreLaidOutAgain()
{
    // Laid out again at another width and size, the blocks look as if made for it.
    show(everything());
    m_view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const auto blocks = [&](Probe &view) {
        QList<QImage> shown;
        for (int line = 0; line < m_doc->blockCount(); ++line) {
            const RenderedBlock *block = view.blockOfLine(line);
            for (int i = 0; block && block->isPending() && i < 200; ++i) { // (Formulas are drawn on a worker.)
                QTest::qWait(10);
                view.grab();
                block = view.blockOfLine(line);
            }
            if (!block || block->height() <= 0)
                continue;
            QImage image(qCeil(block->contentWidth()), qCeil(block->height()), QImage::Format_RGB32);
            image.fill(theme::color(theme::Role::editor));
            QPainter painter(&image);
            block->paint(painter, {}, block->contentWidth(), {});
            painter.end();
            shown.append(image);
        }
        return shown;
    };
    const auto check = [&](const char *what) {
        m_view->grab();
        Probe fresh(m_model);
        fresh.setMarkdownEditing(true);
        fresh.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        fresh.setFont(m_view->font());
        fresh.resize(m_view->size());
        fresh.show();
        QVERIFY(QTest::qWaitForWindowExposed(&fresh));
        fresh.grab();
        const QList<QImage> again = blocks(*m_view);
        const QList<QImage> made = blocks(fresh);
        QVERIFY(made.size() > 90);
        QCOMPARE(again.size(), made.size());
        for (int i = 0; i < made.size(); ++i)
            QVERIFY2(again[i] == made[i], qPrintable(QStringLiteral("%1 %2").arg(QLatin1String(what)).arg(i)));
    };
    blocks(*m_view);
    m_view->resize(560, 700);
    check("narrower");
    m_view->resize(900, 700);
    check("wider");
    QFont font = m_view->font();
    font.setPointSizeF(font.pointSizeF() * 1.4);
    m_view->setFont(font);
    check("larger");
}

void TestNoteBoxes::textTypedInASectionIsMovedIn()
{
    show(nested);
    QVERIFY(m_view->setFolded(2, false));
    const qreal step = RenderedBlock::sectionIndent(1);
    const auto indentAt = [&](const QString &word) {
        m_view->grab();
        const RenderedBlock *block = m_view->blockOfLine(m_doc->find(word).blockNumber());
        return block ? block->indent() : -1;
    };
    QCOMPARE(indentAt(QStringLiteral("Outer text")), step);
    // A paragraph more, before and after it is parsed.
    caretTo(5, 11);
    QTest::keyClick(m_view, Qt::Key_Return);
    QTest::keyClicks(m_view, QStringLiteral("Newer"));
    QCOMPARE(indentAt(QStringLiteral("Newer")), step);
    m_model->flush();
    QCOMPARE(indentAt(QStringLiteral("Newer")), step);
    QCOMPARE(indentAt(QStringLiteral("item one")), 2 * step);
    // The end tag of the inner one gone: the rest is in it, and in no other.
    QTextCursor end = m_doc->find(QStringLiteral("</details>"));
    end.removeSelectedText();
    m_model->flush();
    QCOMPARE(indentAt(QStringLiteral("item one")), step);
    QCOMPARE(indentAt(QStringLiteral("Newer")), 0.0);
    QCOMPARE(indentAt(QStringLiteral("After.")), 0.0);
    m_doc->undo();
    m_model->flush();
    QCOMPARE(indentAt(QStringLiteral("item one")), 2 * step);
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
    const QString sections = QStringLiteral(
        "Text before the sections, long enough to show where the lines of the page start and end, and where they go on.\n\n"
        "<details open>\n<summary>All measurements</summary>\n\n"
        "Pass 1 lasted 9 minutes, pass 2 lasted 11. The station heard both from the horizon up, and lost the second early.\n\n"
        "### By pass\n\n| Pass | Start | Length |\n|---|---|---|\n| 1 | 06:12 | 9 min |\n| 2 | 07:48 | 11 min |\n\n"
        "> [!NOTE]\n> Times are local.\n\n"
        "<details open>\n<summary>How they were made</summary>\n\n- by hand\n- with a clock\n  - checked twice\n\n"
        "```python\ndef period(height):\n    return 2 * pi * sqrt(height ** 3 / MU)\n```\n\n"
        "$$\nT = 2\\pi\\sqrt{\\frac{a^3}{\\mu}}\n$$\n\n> An ordinary quote.\n\n"
        "<details>\n<summary>Closed, in both</summary>\n\nHidden.\n\n</details>\n\n</details>\n\n"
        "Back in the outer section.\n\n</details>\n\nNext paragraph, after all of it.\n");
    const int formula = int(sections.left(sections.indexOf(QStringLiteral("$$"))).count(u'\n'));
    const QString themeId = theme::currentThemeId();
    const QList<std::pair<const char *, QColor>> dark = {
        {"editor", QColor(0x1e1e1e)}, {"text", QColor(0xd4d4d4)}, {"mutedText", QColor(0x9d9d9d)},
        {"surface", QColor(0x252526)}, {"sideBar", QColor(0x252526)}, {"codeBlock", QColor(0x2a2a2a)}, {"divider", QColor(0x454545)},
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
        // Sections in sections, open, with all they can hold.
        m_view->setReadMode(false);
        m_view->setReadOnly(false);
        m_view->resize(760, 1500);
        show(sections);
        QTRY_VERIFY((m_view->grab(), !m_view->blockOfLine(formula)->isPending()));
        save(QStringLiteral("nested-scroll") + suffix);
        m_view->setReadOnly(true);
        columns(1200, 620);
        save(QStringLiteral("nested-columns") + suffix);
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
