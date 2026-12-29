// Following a file another program writes: a view that showed the end of the
// text shows the new end after a reload; any other does not move.
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "MainWindow.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "editor/TextView.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTimer>
#include <QWheelEvent>

using vn::DocumentTab;
using vn::TextView;
using Mode = DocumentTab::ViewMode;

class TestFollow : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void followsAtTheEnd_data() { layouts(); }
    void followsAtTheEnd();
    void staysAnywhereElse_data() { layouts(); }
    void staysAnywhereElse();
    void blankLinesAfterTheEnd_data() { layouts(); }
    void blankLinesAfterTheEnd();
    void aShortFileFillsTheScreenFirst_data() { layouts(); }
    void aShortFileFillsTheScreenFirst();
    void scrollingStopsAndStarts_data() { layouts(); }
    void scrollingStopsAndStarts();
    void theCaretStopsAndStarts_data() { layouts(); }
    void theCaretStopsAndStarts();
    void columnsMoveOnAsChosen_data();
    void columnsMoveOnAsChosen();
    void caretSelectionUndoAndFoldsStay();
    void aFileWrittenAgain_data();
    void aFileWrittenAgain();
    void anEditOfTheUserEndsIt();
    void openingAFoldEndsIt();
    void aClosedSectionComesIn();
    void aTabBehindGoesThereWhenShown_data() { layouts(); }
    void aTabBehindGoesThereWhenShown();
    void aTabBehindKeepsItsPlace_data() { layouts(); }
    void aTabBehindKeepsItsPlace();
    void aRevertStays();
    void manySmallAdditions_data() { layouts(); }
    void manySmallAdditions();
    void aLargeFileThatGrows_data() { layouts(); }
    void aLargeFileThatGrows();
    void closingWithACellOpen_data();
    void closingWithACellOpen();
    void screenshots();

private:
    void layouts();
    static QByteArray paragraphs(int from, int count);
    void write(const QByteArray &text, bool append = false);
    // Opens the file in the layout of the test's row (Source without one).
    void open(const QByteArray &text, Mode mode, bool locked, bool columns);
    void open(const QByteArray &text);
    void grow(const QByteArray &text);
    QList<TextView *> shown() const;
    bool atEnd() const;
    void toEnd();
    void wheel(int notches);
    QString lastLine() const { return m_tab->document()->findBlockByNumber(lastTextLine()).text(); }
    int lastTextLine() const;
    // The first line on the screen of the view worked in.
    int top() const;

    QTemporaryDir m_dir;
    QString m_path;
    std::unique_ptr<DocumentTab> m_tab;
};

void TestFollow::initTestCase()
{
    QVERIFY(m_dir.isValid());
    vn::theme::apply(*qApp);
    QApplication::setCursorFlashTime(0); // (Pictures are compared.)
}

void TestFollow::init()
{
    m_tab.reset();
    static int n = 0;
    m_path = m_dir.filePath(QStringLiteral("grows-%1.md").arg(++n));
}

void TestFollow::layouts()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<bool>("locked");
    QTest::addColumn<bool>("columns");
    QTest::newRow("source, scroll") << int(Mode::Source) << false << false;
    QTest::newRow("source, columns") << int(Mode::Source) << false << true;
    QTest::newRow("source and visual") << int(Mode::SourceVisual) << false << false;
    QTest::newRow("visual editor, scroll") << int(Mode::Visual) << false << false;
    QTest::newRow("visual editor, columns") << int(Mode::Visual) << false << true;
    QTest::newRow("view only, scroll") << int(Mode::Visual) << true << false;
    QTest::newRow("view only, columns") << int(Mode::Visual) << true << true;
}

QByteArray TestFollow::paragraphs(int from, int count)
{
    QByteArray text;
    for (int i = from; i < from + count; ++i) {
        text += "Paragraph " + QByteArray::number(i)
                + " says what the station heard while the satellite was above the hills, and for how long.\n\n";
    }
    return text;
}

void TestFollow::write(const QByteArray &text, bool append)
{
    QFile file(m_path);
    QVERIFY(file.open(append ? QIODevice::WriteOnly | QIODevice::Append : QIODevice::WriteOnly));
    QCOMPARE(file.write(text), text.size());
}

void TestFollow::open(const QByteArray &text)
{
    QFETCH(int, mode);
    QFETCH(bool, locked);
    QFETCH(bool, columns);
    open(text, Mode(mode), locked, columns);
}

void TestFollow::open(const QByteArray &text, Mode mode, bool locked, bool columns)
{
    write(text);
    m_tab = std::make_unique<DocumentTab>();
    QVERIFY(m_tab->load(m_path));
    m_tab->resize(1000, 620);
    m_tab->setVisualLocked(locked);
    m_tab->setViewMode(mode);
    m_tab->setColumns(columns);
    m_tab->show();
    m_tab->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(m_tab.get()));
    m_tab->editor()->setFocus();
    if (m_tab->visualView() && m_tab->visualView()->isVisible()) {
        QTRY_VERIFY_WITH_TIMEOUT(!m_tab->file()->markdownModel()->isParsingInBackground(), 60000);
        if (columns)
            QTRY_VERIFY(m_tab->visualView()->showsReadColumns());
    }
    m_tab->grab();
    QCoreApplication::processEvents();
}

void TestFollow::grow(const QByteArray &text)
{
    write(text, true);
    const int before = m_tab->document()->characterCount();
    m_tab->file()->checkDisk();
    // (A large file is read on a worker.)
    QTRY_VERIFY_WITH_TIMEOUT(m_tab->document()->characterCount() > before, 30000);
}

QList<TextView *> TestFollow::shown() const
{
    QList<TextView *> views;
    if (m_tab->sourceView()->isVisible())
        views.append(m_tab->sourceView());
    if (m_tab->visualView() && m_tab->visualView()->isVisible())
        views.append(m_tab->visualView());
    return views;
}

int TestFollow::lastTextLine() const
{
    QTextBlock block = m_tab->document()->lastBlock();
    while (block.isValid() && block.text().trimmed().isEmpty())
        block = block.previous();
    return block.blockNumber();
}

int TestFollow::top() const
{
    if (m_tab->isReadMode())
        return m_tab->visualView()->readLineRange().first;
    return m_tab->editor()->topLine();
}

bool TestFollow::atEnd() const
{
    const QList<TextView *> views = shown();
    return !views.isEmpty() && std::all_of(views.begin(), views.end(), [this](TextView *view) {
        // (By the lines on the screen too, as the status bar says them.)
        const bool line = view == m_tab->visualView() && m_tab->isReadMode()
                              ? m_tab->visualView()->readLineRange().second >= lastTextLine()
                              : view->isLineShown(lastTextLine());
        return view->showsTextEnd() && line;
    });
}

void TestFollow::wheel(int notches)
{
    QWidget *viewport = m_tab->editor()->viewport();
    const QPointF at = viewport->rect().center();
    for (int i = 0; i < qAbs(notches); ++i) {
        QWheelEvent event(at, viewport->mapToGlobal(at), {}, QPoint(0, notches > 0 ? 120 : -120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(viewport, &event);
    }
}

// As the wheel gets there: down until the last line shows.
void TestFollow::toEnd()
{
    for (int i = 0; i < 400 && !atEnd(); ++i) {
        wheel(-1);
        for (TextView *view : shown())
            view->grab();
    }
}

void TestFollow::followsAtTheEnd()
{
    open(paragraphs(1, 60));
    QVERIFY(!atEnd());
    toEnd();
    QVERIFY(atEnd());
    // A line, some, more than a screen and much more.
    int next = 61;
    for (const int count : {1, 1, 3, 40, 300, 1}) {
        grow(paragraphs(next, count));
        next += count;
        QCOMPARE(lastLine().section(u' ', 1, 1).toInt(), next - 1);
        // At once: no frame shows the old place, or the new text as source.
        QVERIFY2(atEnd(), qPrintable(QString::number(count)));
        if (m_tab->visualView() && m_tab->visualView()->isVisible())
            QVERIFY(!m_tab->visualView()->renderedTextAt(lastTextLine()).isEmpty());
        m_tab->grab();
        QTest::qWait(150); // (The reparse of an edit, were one to come.)
        QVERIFY(atEnd());
    }
}

void TestFollow::staysAnywhereElse()
{
    open(paragraphs(1, 300));
    toEnd();
    wheel(12);
    QVERIFY(!atEnd());
    const auto pictures = [this] {
        QList<QImage> images;
        m_tab->grab();
        QCoreApplication::processEvents();
        for (TextView *view : shown())
            images.append(view->viewport()->grab().toImage());
        return images;
    };
    pictures();
    const QList<QImage> before = pictures();
    for (int i = 0; i < 3; ++i) {
        grow(paragraphs(301 + 40 * i, 40));
        if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty()) {
            before.first().save(dir + QStringLiteral("/stay-before.png"));
            pictures().first().save(dir + QStringLiteral("/stay-after.png"));
        }
        QCOMPARE(pictures(), before);
        QTest::qWait(150);
        QCOMPARE(pictures(), before);
    }
}

void TestFollow::blankLinesAfterTheEnd()
{
    open(paragraphs(1, 60) + QByteArray(80, '\n'));
    // As far as the last line of text, not the blank ones.
    toEnd();
    QVERIFY(atEnd());
    grow(paragraphs(61, 3) + QByteArray(80, '\n'));
    QVERIFY(atEnd());
    grow(paragraphs(64, 1));
    QVERIFY(atEnd());
}

void TestFollow::aShortFileFillsTheScreenFirst()
{
    // All of it shows: nothing moves until there is more than a screen.
    open("# Log\n\n");
    TextView *view = m_tab->editor();
    int moved = 0;
    for (int i = 1; i <= 60; ++i) {
        const int top = this->top();
        grow(paragraphs(i, 1));
        QVERIFY2(atEnd(), qPrintable(QString::number(i)));
        moved += this->top() != top;
        if (i <= 4)
            QCOMPARE(this->top(), 0);
    }
    QVERIFY(moved > 0);
}

void TestFollow::scrollingStopsAndStarts()
{
    open(paragraphs(1, 80));
    toEnd();
    grow(paragraphs(81, 1));
    QVERIFY(atEnd());
    // Back by the wheel: it stays there.
    wheel(8);
    QVERIFY(!atEnd());
    const int top = this->top();
    grow(paragraphs(82, 5));
    QCOMPARE(this->top(), top);
    QVERIFY(!atEnd());
    // To the end again: it follows again.
    toEnd();
    grow(paragraphs(87, 5));
    QVERIFY(atEnd());
    // A page back, and forward.
    m_tab->editor()->scrollPage(false);
    m_tab->editor()->scrollPage(false);
    QVERIFY(!atEnd());
    grow(paragraphs(92, 5));
    QVERIFY(!atEnd());
    // (Of a split, the half read: the other is level with it.)
    TextView *view = m_tab->editor();
    for (int i = 0; i < 20 && !view->showsTextEnd(); ++i)
        QTest::keyClick(view, Qt::Key_PageDown);
    QVERIFY(view->showsTextEnd());
    grow(paragraphs(97, 5));
    QVERIFY(view->showsTextEnd());
}

void TestFollow::theCaretStopsAndStarts()
{
    open(paragraphs(1, 80));
    TextView *view = m_tab->editor();
    toEnd();
    QVERIFY(atEnd());
    // A click on a line above the last, which still shows.
    const int above = lastTextLine() - 4;
    QPoint point;
    for (int y = 10; y < view->viewport()->height() && point.isNull(); y += 6) {
        for (int x = 80; x < view->viewport()->width() && point.isNull(); x += 60) {
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, QPoint(x, y));
            if (view->textCursor().blockNumber() == above)
                point = {x, y};
        }
    }
    QVERIFY(!point.isNull());
    QVERIFY(atEnd());
    const int top = this->top();
    grow(paragraphs(81, 30));
    QCOMPARE(this->top(), top);
    QVERIFY(!atEnd());
    // The caret at the end again.
    QTextCursor end(m_tab->document());
    end.movePosition(QTextCursor::End);
    view->setTextCursor(end);
    toEnd();
    QVERIFY(atEnd());
    grow(paragraphs(111, 30));
    QVERIFY(atEnd());
}

void TestFollow::columnsMoveOnAsChosen_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("move");
    for (const auto &[name, mode] : {std::pair("source", Mode::Source), {"visual", Mode::Visual}}) {
        QTest::addRow("%s, by a column", name) << int(mode) << int(vn::md::CaretMove::Column);
        QTest::addRow("%s, by lines", name) << int(mode) << int(vn::md::CaretMove::Lines);
        QTest::addRow("%s, by a page", name) << int(mode) << int(vn::md::CaretMove::Page);
    }
}

void TestFollow::columnsMoveOnAsChosen()
{
    QFETCH(int, mode);
    QFETCH(int, move);
    open(paragraphs(1, 80), Mode(mode), false, true);
    m_tab->setReadColumns(2);
    m_tab->setCaretMove(vn::md::CaretMove(move));
    TextView *view = m_tab->editor();
    const auto range = [&] {
        return Mode(mode) == Mode::Source ? view->columnLineRange() : m_tab->visualView()->readLineRange();
    };
    m_tab->grab();
    QCOMPARE(m_tab->columnsShownCount(), 2);
    if (Mode(mode) == Mode::Source)
        view->columnsToEnd();
    else
        m_tab->visualView()->readToEnd();
    m_tab->grab();
    QVERIFY(atEnd());
    int next = 81;
    int moves = 0;
    for (int i = 0; i < 40; ++i) {
        const auto before = range();
        grow(paragraphs(next++, 1));
        QVERIFY(atEnd());
        const auto now = range();
        if (now.first == before.first)
            continue;
        ++moves;
        const int lines = before.second - before.first;
        const int gone = now.first - before.first;
        // (What went off at the left, of a screen of two columns.)
        switch (vn::md::CaretMove(move)) {
        case vn::md::CaretMove::Column:
            QVERIFY2(gone > lines / 4 && gone < lines * 3 / 4, qPrintable(QStringLiteral("%1 of %2").arg(gone).arg(lines)));
            break;
        case vn::md::CaretMove::Lines:
            QVERIFY2(gone < lines / 3, qPrintable(QStringLiteral("%1 of %2").arg(gone).arg(lines)));
            break;
        case vn::md::CaretMove::Page:
            QVERIFY2(gone >= lines - 2, qPrintable(QStringLiteral("%1 of %2").arg(gone).arg(lines)));
            break;
        }
    }
    QVERIFY(moves > 0);
}

void TestFollow::caretSelectionUndoAndFoldsStay()
{
    open("# One\n\n```\ncode\n```\n\n" + paragraphs(1, 60), Mode::Visual, false, false);
    vn::VisualView *view = m_tab->visualView();
    view->collapseAllBlocks();
    const auto folds = view->foldState();
    QTextCursor selection(m_tab->document());
    selection.setPosition(20);
    selection.setPosition(60, QTextCursor::KeepAnchor);
    view->setTextCursor(selection);
    toEnd();
    QVERIFY(atEnd());
    const QString before = m_tab->text();
    grow(paragraphs(61, 5));
    QVERIFY(atEnd());
    QCOMPARE(view->textCursor().anchor(), 20);
    QCOMPARE(view->textCursor().position(), 60);
    QCOMPARE(view->foldState(), folds);
    QVERIFY(!m_tab->isModified());
    m_tab->document()->undo(); // (A reload is one step, as it always was.)
    QCOMPARE(m_tab->text(), before);
}

void TestFollow::aFileWrittenAgain_data()
{
    QTest::addColumn<QByteArray>("text");
    QTest::addColumn<bool>("follows");
    const QByteArray old = paragraphs(1, 80);
    QTest::newRow("the same and more") << old + paragraphs(81, 40) << true;
    // (The last line written further: no plain addition to the bytes.)
    QTest::newRow("the last line changed, and more") << old.chopped(12) + " at all.\n\n" + paragraphs(81, 40) << true;
    QTest::newRow("another start, longer") << "Something new.\n\n" + old + paragraphs(81, 40) << false;
    QTest::newRow("other text") << QByteArray("Other words altogether.\n\n").repeated(400) << false;
}

void TestFollow::aFileWrittenAgain()
{
    QFETCH(QByteArray, text);
    QFETCH(bool, follows);
    open(paragraphs(1, 80), Mode::Source, false, false);
    toEnd();
    QVERIFY(atEnd());
    write(text);
    m_tab->file()->checkDisk();
    QCOMPARE(m_tab->text().toUtf8(), text);
    QCOMPARE(atEnd(), follows);
}

void TestFollow::anEditOfTheUserEndsIt()
{
    // The end was followed; then lines are put in above it, which push it off
    // the screen: a picture or a parse that comes later does not pull the
    // view back there.
    open(paragraphs(1, 80), Mode::Visual, false, false);
    TextView *view = m_tab->editor();
    toEnd();
    grow(paragraphs(81, 3));
    QVERIFY(atEnd());
    const int top = this->top();
    QTextCursor cursor(m_tab->document()->findBlockByNumber(lastTextLine() - 4));
    cursor.insertText(QString::fromUtf8(paragraphs(200, 30)));
    QTRY_VERIFY(!atEnd()); // (Once it is parsed.)
    QTest::qWait(300);
    QCOMPARE(this->top(), top);
}

void TestFollow::openingAFoldEndsIt()
{
    QByteArray code = "```\n";
    for (int i = 0; i < 100; ++i)
        code += "line " + QByteArray::number(i) + "\n";
    code += "```\n\n";
    open(paragraphs(1, 40) + code, Mode::Visual, true, false);
    vn::VisualView *view = m_tab->visualView();
    view->collapseAllBlocks();
    toEnd();
    grow(paragraphs(41, 1));
    QVERIFY(atEnd());
    view->expandAll();
    QVERIFY(!atEnd());
    const int top = this->top();
    grow(paragraphs(42, 1));
    QCOMPARE(this->top(), top);
}

void TestFollow::aClosedSectionComesIn()
{
    // A section shows its summary alone: that is the end then, and what goes
    // on after it is followed.
    for (const bool columns : {false, true}) {
        init();
        open(paragraphs(1, 60), Mode::Visual, true, columns);
        toEnd();
        QVERIFY(atEnd());
        grow("<details>\n<summary>The log</summary>\n\n" + paragraphs(61, 40) + "</details>\n\n");
        QVERIFY(m_tab->editor()->showsTextEnd());
        grow(paragraphs(101, 2));
        QVERIFY(atEnd());
        m_tab->grab();
        QTest::qWait(200);
        QVERIFY(atEnd());
    }
}

void TestFollow::aTabBehindGoesThereWhenShown()
{
    open(paragraphs(1, 80));
    toEnd();
    QVERIFY(atEnd());
    m_tab->hide();
    for (int i = 0; i < 3; ++i)
        grow(paragraphs(81 + 30 * i, 30));
    m_tab->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_tab.get()));
    m_tab->grab();
    QTRY_VERIFY(atEnd());
    // One not at the end stays where it was.
    wheel(12);
    m_tab->grab();
    const int top = this->top();
    m_tab->hide();
    grow(paragraphs(171, 30));
    m_tab->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_tab.get()));
    m_tab->grab();
    QCOMPARE(this->top(), top);
}

// Within a paragraph of many lines on the screen, one in the source.
void TestFollow::aTabBehindKeepsItsPlace()
{
    QByteArray text;
    for (int i = 0; i < 30; ++i)
        text += paragraphs(i, 12).replace("\n\n", " ") + "\n\n";
    open(text);
    for (int notches = -9; notches >= -12; --notches) {
        wheel(notches);
        m_tab->grab();
        const int top = this->top();
        const qreal position = m_tab->editor()->topLinePosition();
        m_tab->hide();
        grow(paragraphs(171, 30));
        m_tab->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_tab.get()));
        m_tab->grab();
        QCOMPARE(this->top(), top);
        if (!m_tab->isReadMode())
            QVERIFY2(qAbs(m_tab->editor()->topLinePosition() - position) < 0.02,
                     qPrintable(QStringLiteral("%1 -> %2").arg(position).arg(m_tab->editor()->topLinePosition())));
    }
}

void TestFollow::aRevertStays()
{
    open(paragraphs(1, 80), Mode::Source, false, false);
    toEnd();
    const int top = this->top();
    write(paragraphs(81, 40), true);
    QVERIFY(m_tab->file()->revert());
    QCOMPARE(this->top(), top);
}

void TestFollow::manySmallAdditions()
{
    // A line every 50 ms, taken in by the app itself. It reads the file at
    // most every half second, so there are few reloads, each one a step on.
    open(paragraphs(1, 80));
    toEnd();
    QVERIFY(atEnd());
    QSignalSpy reloads(m_tab->file(), &vn::TextFile::reloaded);
    int framesOff = 0;
    const QObject here; // (A look still queued goes with it, and so with what it counts in.)
    connect(m_tab->file(), &vn::TextFile::reloaded, &here, [&] { framesOff += !atEnd(); }, Qt::QueuedConnection);
    QElapsedTimer timer;
    timer.start();
    int n = 81;
    int back = 0;
    int top = this->top();
    qint64 longest = 0;
    while (timer.elapsed() < 4000) {
        write(paragraphs(n++, 1), true);
        QElapsedTimer turn;
        turn.start();
        QTest::qWait(50);
        longest = qMax(longest, turn.elapsed());
        const int now = this->top();
        back += now < top;
        top = now;
    }
    QTRY_COMPARE_WITH_TIMEOUT(lastLine().section(u' ', 1, 1).toInt(), n - 1, 10000);
    QVERIFY(atEnd());
    qInfo("%d lines, %d reloads, longest turn %lld ms", n - 81, int(reloads.count()), longest);
    QVERIFY(reloads.count() >= 2);
    QVERIFY2(reloads.count() <= timer.elapsed() / 450 + 1, qPrintable(QString::number(reloads.count())));
    QCOMPARE(framesOff, 0);
    QCOMPARE(back, 0);
}

void TestFollow::aLargeFileThatGrows()
{
    // 1 MB: read and parsed on workers. What comes in shows at once, rendered.
    open(paragraphs(1, 11000));
    TextView *view = m_tab->editor();
    QTextCursor end(m_tab->document());
    end.movePosition(QTextCursor::End);
    view->setTextCursor(end);
    toEnd();
    QVERIFY(atEnd());
    QTest::qWait(300);
    qint64 longest = 0;
    int n = 11001;
    for (int i = 0; i < 6; ++i) {
        write(paragraphs(n++, 1), true);
        const int before = m_tab->document()->characterCount();
        qint64 took = 0;
        bool shows = false;
        bool rendered = true;
        const auto after = connect(m_tab->file(), &vn::TextFile::reloaded, this, [&] {
            shows = atEnd();
            if (m_tab->visualView() && m_tab->visualView()->isVisible())
                rendered = !m_tab->visualView()->renderedTextAt(lastTextLine()).isEmpty();
        });
        m_tab->file()->checkDisk();
        QElapsedTimer all;
        all.start();
        while (m_tab->document()->characterCount() == before && all.elapsed() < 30000) {
            QElapsedTimer turn;
            turn.start();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            took = qMax(took, turn.elapsed());
        }
        disconnect(after);
        QVERIFY(shows);
        QVERIFY(rendered);
        longest = qMax(longest, took);
        m_tab->grab();
        QTest::qWait(250); // (The parse of it lands.)
        QVERIFY(atEnd());
    }
    qInfo("longest turn of the event loop: %lld ms", longest);
}

void TestFollow::closingWithACellOpen_data()
{
    QTest::addColumn<QString>("what");
    for (const char *what : {"tab", "tab, others left", "window", "deleted"})
        QTest::newRow(what) << QString::fromLatin1(what);
}

void TestFollow::closingWithACellOpen()
{
    // The box over a table's cell ends when the focus leaves it, which it
    // also does while the view is taken down.
    QFETCH(QString, what);
    write("| Name | State |\n| --- | --- |\n| Linux | done |\n\nText.\n");
    auto *window = new vn::MainWindow;
    QPointer<vn::MainWindow> alive(window);
    window->resize(900, 600);
    window->show();
    window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(window));
    if (what == QLatin1String("tab, others left")) {
        const QString other = m_dir.filePath(QStringLiteral("other.md"));
        QFile file(other);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("Other.\n");
        file.close();
        window->openFile(other);
    }
    window->openFile(m_path);
    DocumentTab *tab = window->currentTab();
    QVERIFY(tab);
    tab->setVisualLocked(false);
    tab->setViewMode(Mode::Visual);
    vn::VisualView *view = tab->visualView();
    QVERIFY(view);
    view->setFocus();
    tab->grab();
    QPlainTextEdit *cell = nullptr;
    for (int y = 10; y < 200 && !cell; y += 8) {
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, QPoint(60, y));
        cell = view->viewport()->findChild<QPlainTextEdit *>(QStringLiteral("TableCellEditor"));
    }
    QVERIFY(cell);
    QVERIFY(cell->hasFocus());
    QTest::keyClicks(cell, QStringLiteral(" more")); // (So that ending it edits the document.)
    // (Unsaved changes, then: test_celltext has what comes of them.)
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->button(QMessageBox::Discard)->click();
    });
    answer.start(20);
    if (what.startsWith(QLatin1String("tab")))
        QVERIFY(window->closeTabs(window->currentTabIndex(), vn::MainWindow::CloseScope::This));
    else if (what == QLatin1String("window"))
        QVERIFY(window->close());
    if (what == QLatin1String("deleted"))
        delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
    delete alive;
}

void TestFollow::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR is not set");
    const struct { const char *name; Mode mode; bool locked, columns; } shots[] = {
        {"source-scroll", Mode::Source, false, false}, {"source-columns", Mode::Source, false, true},
        {"split", Mode::SourceVisual, false, false},   {"visual-scroll", Mode::Visual, false, false},
        {"visual-columns", Mode::Visual, false, true}, {"view-only-columns", Mode::Visual, true, true},
    };
    for (const auto &shot : shots) {
        init();
        open(paragraphs(1, 60), shot.mode, shot.locked, shot.columns);
        if (shot.columns) {
            m_tab->resize(1500, 620);
            m_tab->setReadColumns(2);
            m_tab->grab();
        }
        toEnd();
        const QString name = dir + u'/' + QLatin1String(shot.name);
        QVERIFY(m_tab->grab().save(name + QStringLiteral("-1-before.png")));
        grow("## What we learned\n\n" + paragraphs(61, 2) + "- one\n- two\n\n");
        QVERIFY(m_tab->grab().save(name + QStringLiteral("-2-after.png")));
    }
}

QTEST_MAIN(TestFollow)
#include "test_follow.moc"
