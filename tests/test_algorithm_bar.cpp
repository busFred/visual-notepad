// LaTeX algorithms outside code blocks: plain text, with a bar that offers to
// put them in one.
#include "DocumentTab.h"
#include "MainWindow.h"
#include "editor/TextView.h"
#include "markdown/BareAlgorithms.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"

#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>

using namespace vn;

namespace {

const QString algorithm = QStringLiteral("\\begin{algorithm}\n\\caption{Pick}\n\\begin{algorithmic}\n\\STATE $Q$ is empty\n\n"
                                         "\\RETURN $Q$\n\\end{algorithmic}\n\\end{algorithm}");
const QString fenced = QStringLiteral("```pseudocode\n") + algorithm + QStringLiteral("\n```");

} // namespace

class TestAlgorithmBar : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { QVERIFY(m_dir.isValid()); }
    void cleanup() { m_tab.reset(); }

    void showsWhereTheTextCanBeEdited();
    void wrapsEachAsOneUndoStep();
    void wrapsWhatIsThere_data();
    void wrapsWhatIsThere();
    void caretsStayAtTheirText();
    void caretAtTheEndStaysInside();
    void notNowLastsUntilReopened();
    void comesAfterTypingPauses();
    void clickAfterAnEditUsesTheTextAsItIs();
    void costsNothingWithoutOne();
    void longTextIsReadOnAWorker();
    void otherLanguagesHaveNone();
    void worksInColumns_data();
    void worksInColumns();
    void stacksWithTheRemoteImagesBar();

private:
    DocumentTab *open(const QString &text, DocumentTab::ViewMode mode = DocumentTab::ViewMode::Source);
    static bool shows(const DocumentTab *tab)
    {
        const auto *bar = tab->findChild<QFrame *>(QStringLiteral("AlgorithmBanner"));
        return bar && bar->isVisible();
    }
    static QString said(const DocumentTab *tab)
    {
        return tab->findChild<QFrame *>(QStringLiteral("AlgorithmBanner"))->findChild<QLabel *>()->text();
    }
    static QPushButton *button(const DocumentTab *tab, int index)
    {
        return tab->findChild<QFrame *>(QStringLiteral("AlgorithmBanner"))->findChildren<QPushButton *>().at(index);
    }
    static void type(DocumentTab *tab, int position, const QString &text)
    {
        QTextCursor cursor(tab->document());
        cursor.setPosition(position);
        cursor.insertText(text);
    }
    static void screenshot(QWidget *widget, const QString &name)
    {
        if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty())
            QVERIFY(widget->grab().save(dir + u'/' + name));
    }

    QTemporaryDir m_dir;
    int m_files = 0;
    std::unique_ptr<DocumentTab> m_tab;
};

DocumentTab *TestAlgorithmBar::open(const QString &text, DocumentTab::ViewMode mode)
{
    const QString path = m_dir.filePath(QStringLiteral("notes%1.md").arg(m_files++));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8()) < 0)
        return nullptr;
    file.close();
    m_tab = std::make_unique<DocumentTab>();
    if (!m_tab->load(path))
        return nullptr;
    m_tab->setVisualLocked(false);
    m_tab->setViewMode(mode);
    m_tab->resize(900, 600);
    m_tab->show();
    QCoreApplication::processEvents(); // (The bar takes its place.)
    return m_tab.get();
}

void TestAlgorithmBar::showsWhereTheTextCanBeEdited()
{
    DocumentTab *tab = open(QStringLiteral("Text\n\n") + algorithm + u'\n');
    QVERIFY(shows(tab));
    QCOMPARE(said(tab), QStringLiteral("This file has an algorithm outside a code block."));
    QCOMPARE(button(tab, 0)->text(), QStringLiteral("Put It in a Code Block"));
    QCOMPARE(button(tab, 1)->text(), QStringLiteral("Not Now"));
    // Above the views.
    QVERIFY(tab->sourceView()->mapTo(tab, QPoint()).y() >= button(tab, 0)->height());
    // One row; the views have the rest.
    QVERIFY(tab->sourceView()->height() > tab->height() - 2 * button(tab, 0)->height());
    tab->setViewMode(DocumentTab::ViewMode::SourceVisual);
    QVERIFY(shows(tab));
    tab->setViewMode(DocumentTab::ViewMode::Visual);
    QVERIFY(shows(tab));
    // View Only.
    tab->setVisualLocked(true);
    QVERIFY(!shows(tab));
    tab->setVisualLocked(false);
    QVERIFY(shows(tab));
    // The text is as it was.
    QVERIFY(!tab->isModified());
    QVERIFY(!shows(open(QStringLiteral("Text\n\n") + fenced + u'\n')));
}

void TestAlgorithmBar::wrapsEachAsOneUndoStep()
{
    const QString text = algorithm + QStringLiteral("\nText\n") + algorithm + u'\n' + algorithm + QStringLiteral("\n\nEnd\n");
    DocumentTab *tab = open(text, DocumentTab::ViewMode::SourceVisual);
    QVERIFY(shows(tab));
    QCOMPARE(said(tab), QStringLiteral("This file has 3 algorithms outside a code block."));
    QCOMPARE(button(tab, 0)->text(), QStringLiteral("Put Them in Code Blocks"));
    QTest::mouseClick(button(tab, 0), Qt::LeftButton);
    const QString wrapped = fenced + QStringLiteral("\n\nText\n\n") + fenced + QStringLiteral("\n\n") + fenced
                            + QStringLiteral("\n\nEnd\n");
    QCOMPARE(tab->text(), wrapped);
    QVERIFY(!shows(tab));
    QTRY_VERIFY(tab->visualView()->renderedTextAt(0).startsWith(QStringLiteral("Algorithm 1: Pick")));
    tab->sourceView()->undo();
    QCOMPARE(tab->text(), text);
    // (One undo took it all back.) It is offered again.
    QTRY_VERIFY(shows(tab));
    tab->sourceView()->redo();
    QCOMPARE(tab->text(), wrapped);
    QTRY_VERIFY(!shows(tab));
}

void TestAlgorithmBar::wrapsWhatIsThere_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("expected");
    QTest::newRow("alone") << algorithm << fenced;
    QTest::newRow("with a last line break") << algorithm + u'\n' << fenced + u'\n';
    QTest::newRow("between texts") << QStringLiteral("a\n") + algorithm + QStringLiteral("\nb")
                                   << QStringLiteral("a\n\n") + fenced + QStringLiteral("\n\nb");
    QTest::newRow("blank lines there") << QStringLiteral("a\n\n") + algorithm + QStringLiteral("\n\nb\n")
                                       << QStringLiteral("a\n\n") + fenced + QStringLiteral("\n\nb\n");
    QTest::newRow("beside one in a block") << fenced + u'\n' + algorithm + u'\n' << fenced + QStringLiteral("\n\n") + fenced + u'\n';
    QTest::newRow("backticks in it")
        << QStringLiteral("\\begin{algorithm}\n```\nx\n```\n\\end{algorithm}\n")
        << QStringLiteral("````pseudocode\n\\begin{algorithm}\n```\nx\n```\n\\end{algorithm}\n````\n");
    QTest::newRow("one not closed after it") << algorithm + QStringLiteral("\n\n\\begin{algorithm}\nx\n")
                                             << fenced + QStringLiteral("\n\n\\begin{algorithm}\nx\n");
}

void TestAlgorithmBar::wrapsWhatIsThere()
{
    QFETCH(QString, text);
    QFETCH(QString, expected);
    DocumentTab *tab = open(text);
    QVERIFY(shows(tab));
    QCOMPARE(said(tab), QStringLiteral("This file has an algorithm outside a code block."));
    button(tab, 0)->click();
    QCOMPARE(tab->text(), expected);
    QVERIFY(!shows(tab));
    tab->sourceView()->undo();
    QCOMPARE(tab->text(), text);
}

void TestAlgorithmBar::caretsStayAtTheirText()
{
    const QString text = QStringLiteral("Before\n") + algorithm + QStringLiteral("\nAfter\n");
    const int start = int(text.indexOf(algorithm));
    const int end = start + int(algorithm.size());
    const int shift = int(QStringLiteral("\n```pseudocode\n").size());
    const QList<std::pair<int, int>> carets = {{2, 2},
                                               {start, start + shift},
                                               {start + 20, start + 20 + shift},
                                               {end, end + shift},
                                               {end + 3, end + 3 + shift + int(QStringLiteral("```\n\n").size())}};
    for (const auto &[before, after] : carets) {
        DocumentTab *tab = open(text);
        QTextCursor cursor(tab->document());
        cursor.setPosition(before);
        tab->sourceView()->setTextCursor(cursor);
        button(tab, 0)->click();
        QCOMPARE(tab->sourceView()->textCursor().position(), after);
        QVERIFY(!tab->sourceView()->hasSelection());
    }
}

void TestAlgorithmBar::caretAtTheEndStaysInside()
{
    DocumentTab *tab = open(algorithm, DocumentTab::ViewMode::SourceVisual);
    std::unique_ptr<DocumentTab> other(tab->openAnotherView());
    for (DocumentTab *t : {tab, other.get()}) {
        QTextCursor cursor(t->document());
        cursor.movePosition(QTextCursor::End);
        t->sourceView()->setTextCursor(cursor);
    }
    button(tab, 0)->click();
    QCOMPARE(tab->text(), fenced);
    for (DocumentTab *t : {tab, other.get()}) {
        QCOMPARE(t->sourceView()->textCursor().block().text(), QStringLiteral("\\end{algorithm}"));
        QVERIFY(t->sourceView()->textCursor().atBlockEnd());
    }
}

void TestAlgorithmBar::notNowLastsUntilReopened()
{
    DocumentTab *tab = open(algorithm + u'\n');
    const QString path = tab->path();
    std::unique_ptr<DocumentTab> other(tab->openAnotherView());
    other->resize(600, 400);
    other->show();
    QVERIFY(shows(tab) && shows(other.get()));
    button(tab, 1)->click();
    // For the document: in every tab of it.
    QVERIFY(!shows(tab) && !shows(other.get()));
    QVERIFY(!tab->isModified());
    type(tab, 0, algorithm + QStringLiteral("\n\n"));
    tab->setViewMode(DocumentTab::ViewMode::SourceVisual);
    QTest::qWait(BareAlgorithms::delay + 200);
    QVERIFY(!shows(tab) && !shows(other.get()));
    other.reset();
    m_tab = std::make_unique<DocumentTab>();
    QVERIFY(m_tab->load(path));
    m_tab->setVisualLocked(false);
    m_tab->show();
    QVERIFY(shows(m_tab.get()));
}

void TestAlgorithmBar::comesAfterTypingPauses()
{
    DocumentTab *tab = open(QStringLiteral("Text\n\n"));
    QVERIFY(!shows(tab));
    int parses = BareAlgorithms::parseCount();
    for (const QChar c : algorithm + u'\n')
        type(tab, tab->document()->characterCount() - 1, QString(c));
    // Nothing is parsed for it while typing goes on.
    QCOMPARE(BareAlgorithms::parseCount(), parses);
    QTRY_VERIFY(shows(tab));
    QCOMPARE(BareAlgorithms::parseCount(), parses + 1);
    // Not closed any more: gone.
    QTextCursor cursor(tab->document());
    cursor.movePosition(QTextCursor::End);
    cursor.movePosition(QTextCursor::PreviousCharacter, QTextCursor::MoveAnchor, 3);
    cursor.insertText(QStringLiteral("x"));
    QTRY_VERIFY(!shows(tab));
    // Made whole again by taking something away.
    parses = BareAlgorithms::parseCount();
    cursor.deletePreviousChar();
    QTRY_VERIFY(shows(tab));
    QCOMPARE(BareAlgorithms::parseCount(), parses + 1);
}

void TestAlgorithmBar::clickAfterAnEditUsesTheTextAsItIs()
{
    DocumentTab *tab = open(algorithm + u'\n');
    type(tab, 0, QStringLiteral("One\n\nTwo\n\n"));
    button(tab, 0)->click();
    QCOMPARE(tab->text(), QStringLiteral("One\n\nTwo\n\n") + fenced + u'\n');
}

void TestAlgorithmBar::costsNothingWithoutOne()
{
    DocumentTab *tab = open(QStringLiteral("Text \\begin{equation}\n\n").repeated(200));
    BareAlgorithms *algorithms = tab->file()->bareAlgorithms();
    QSignalSpy due(algorithms, &BareAlgorithms::due);
    const int parses = BareAlgorithms::parseCount();
    for (int i = 0; i < 50; ++i)
        type(tab, i * 7, QStringLiteral("a"));
    QTest::qWait(BareAlgorithms::delay + 200);
    QCOMPARE(due.count(), 0);
    QCOMPARE(BareAlgorithms::parseCount(), parses);
    // What an edit joins counts too.
    type(tab, 0, QStringLiteral("\\begin{algoXrithm}\n\\end{algorithm}\n\n"));
    QTest::qWait(BareAlgorithms::delay + 200);
    QCOMPARE(due.count(), 0);
    QTextCursor cursor(tab->document());
    cursor.setPosition(int(QStringLiteral("\\begin{algo").size()));
    cursor.deleteChar();
    QTRY_VERIFY(shows(tab));
}

void TestAlgorithmBar::longTextIsReadOnAWorker()
{
    const QString text = QStringLiteral("Some text of a paragraph.\n\n").repeated(12000) + algorithm + u'\n';
    QVERIFY(text.size() > BareAlgorithms::backgroundChars);
    DocumentTab *tab = open(text);
    QTRY_VERIFY(shows(tab));
    button(tab, 0)->click();
    QVERIFY(tab->text().endsWith(fenced + u'\n'));
    QTRY_VERIFY(!shows(tab));
}

void TestAlgorithmBar::otherLanguagesHaveNone()
{
    DocumentTab *tab = open(algorithm + u'\n');
    QVERIFY(shows(tab));
    tab->setLanguage(QStringLiteral("LaTeX"));
    QVERIFY(!shows(tab));
    tab->setLanguage(QStringLiteral("Markdown"));
    QVERIFY(shows(tab));
}

void TestAlgorithmBar::worksInColumns_data()
{
    QTest::addColumn<bool>("visual");
    QTest::newRow("Source") << false;
    QTest::newRow("Visual Editor") << true;
}

void TestAlgorithmBar::worksInColumns()
{
    QFETCH(bool, visual);
    // Several screens of columns, with the algorithm and the caret in the middle.
    const QString words = QStringLiteral("Some words of a paragraph that goes on for more than a line of a column.\n\n").repeated(60);
    const QString text = words + algorithm + QStringLiteral("\n\n") + words;
    DocumentTab *tab = open(text, visual ? DocumentTab::ViewMode::Visual : DocumentTab::ViewMode::Source);
    tab->resize(1200, 600);
    tab->setReadChars(50);
    tab->setColumns(true);
    QCoreApplication::processEvents();
    QVERIFY(tab->showsColumns() && shows(tab));
    TextView *view = tab->editor();
    const int caption = int(text.indexOf(QStringLiteral("Pick")));
    QTextCursor cursor(tab->document());
    cursor.setPosition(caption);
    view->setTextCursor(cursor);
    view->revealCaret();
    const auto caretOnScreen = [&] {
        const auto [first, last] = tab->readLineRange();
        const int line = view->textCursor().blockNumber();
        return first <= line && line <= last;
    };
    QTRY_VERIFY(caretOnScreen());
    QTest::qWait(300);
    screenshot(tab, visual ? QStringLiteral("columns-visual.png") : QStringLiteral("columns-source.png"));
    QTest::mouseClick(button(tab, 0), Qt::LeftButton);
    QCOMPARE(tab->text(), words + fenced + QStringLiteral("\n\n") + words);
    QCoreApplication::processEvents();
    QVERIFY(!shows(tab));
    QVERIFY(tab->showsColumns());
    QCOMPARE(view->textCursor().position(), caption + int(QStringLiteral("```pseudocode\n").size()));
    QTRY_VERIFY(caretOnScreen());
    QTest::qWait(300);
    screenshot(tab, visual ? QStringLiteral("columns-visual-after.png") : QStringLiteral("columns-source-after.png"));
    view->undo();
    QCOMPARE(tab->text(), text);
    QTRY_VERIFY(shows(tab));
    // Columns in View Only: no bar.
    if (visual) {
        tab->setVisualLocked(true);
        QVERIFY(tab->showsColumns() && !shows(tab));
    }
}

void TestAlgorithmBar::stacksWithTheRemoteImagesBar()
{
    // (Never fetched: nobody agrees to it.)
    const QString text = QStringLiteral("# Contacts\n\n![Map](https://example.com/map.png)\n\n"
                                        "To choose a contact, the station does this:\n\n"
                                        "\\begin{algorithm}\n\\caption{Pick the next contact}\n\\begin{algorithmic}\n"
                                        "\\STATE $Q \\gets$ empty list\n\\FOR{each station $s_i$}\n  \\IF{$h_i > 5$}\n"
                                        "    \\STATE add $s_i$ to $Q$\n  \\ENDIF\n\\ENDFOR\n\\RETURN best of $Q$\n"
                                        "\\end{algorithmic}\n\\end{algorithm}\n");
    const auto write = [&](const QString &name, const QString &content) {
        QFile file(m_dir.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(content.toUtf8()) > 0 ? file.fileName() : QString();
    };
    MainWindow window;
    window.resize(1200, 700);
    window.show();
    QVERIFY(window.openFile(write(QStringLiteral("contacts.md"), text)));
    DocumentTab *tab = window.currentTab();
    tab->setVisualLocked(false);
    for (const auto mode : {DocumentTab::ViewMode::Visual, DocumentTab::ViewMode::SourceVisual}) {
        tab->setViewMode(mode);
        QVERIFY(shows(tab));
        auto *remote = tab->visualView()->findChild<QFrame *>(QStringLiteral("RemoteImageBanner"));
        QTRY_VERIFY(remote && remote->isVisible());
        auto *own = tab->findChild<QFrame *>(QStringLiteral("AlgorithmBanner"));
        // One under the other, with nothing between.
        QCOMPARE(remote->mapTo(tab, QPoint()).y(), own->geometry().bottom() + 1);
        // In the same font.
        QCOMPARE(remote->findChild<QLabel *>()->font(), own->findChild<QLabel *>()->font());
        QTest::qWait(500);
        screenshot(&window, mode == DocumentTab::ViewMode::Visual ? QStringLiteral("with-remote-images-visual.png")
                                                                  : QStringLiteral("with-remote-images-split.png"));
    }
    QVERIFY(window.openFile(write(QStringLiteral("notes.md"), QString(text).remove(QStringLiteral("![Map](https://example.com/map.png)\n\n")))));
    tab = window.currentTab();
    tab->setVisualLocked(false);
    tab->setViewMode(DocumentTab::ViewMode::SourceVisual);
    QVERIFY(shows(tab));
    QTest::qWait(500);
    screenshot(&window, QStringLiteral("bar-split.png"));
    button(tab, 0)->click();
    QTRY_VERIFY(tab->visualView()->renderedTextAt(4).startsWith(QStringLiteral("Algorithm 1: Pick the next contact")));
    QVERIFY(!shows(tab));
    QTest::qWait(1500);
    screenshot(&window, QStringLiteral("after-click-split.png"));
    tab->sourceView()->undo(); // (Nothing to ask about when the window closes.)
}

QTEST_MAIN(TestAlgorithmBar)
#include "test_algorithm_bar.moc"
