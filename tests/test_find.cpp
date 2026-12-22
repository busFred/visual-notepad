// Find/replace engine and the find bar.
#include "Settings.h"
#include "ThreadCpuTime.h"
#include "editor/DocumentLayout.h"
#include "editor/FindBar.h"
#include "editor/Search.h"
#include "editor/TextView.h"

#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QTextTable>
#include <QTimer>
#include <QToolButton>

#include <atomic>

using namespace vn;

class TestFind : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init();
    void cleanup();

    void plainSearchIgnoresCaseByDefault();
    void caseAndWholeWord();
    void regexAndScope();
    void regexReplacementGroups();
    void preserveCase();
    void barSeedsFromSelectionAndCounts();
    void enterCyclesMatches();
    void replaceOneThenAll();
    void replaceAllIsOneUndoStep();
    void invalidRegexFlagsField();
    void findSelectionWithoutOpeningBar();
    void altEnterSelectsAllMatches();
    void findAllReportsRanges();
    void enterBeforeDebounceUsesTypedQuery();
    void replaceAllManyMatchesIsOneUndoStep();
    void textSnapshotSearchMatchesDocumentSearch();
    void bigDocumentsSearchOffTheGuiThread_data();
    void bigDocumentsSearchOffTheGuiThread();
    void staleResultsAreDropped();
    void closingCancelsTheSearch();
    void navigationWaitsForTheSearch();
    void replaceAllWaitsForTheSearch();
    void replaceAllReplacesBeyondTheMatchCap_data();
    void replaceAllReplacesBeyondTheMatchCap();
    void catastrophicRegexKeepsTheGuiResponsive();
    void patchedMatchesEqualAFullSearch();
    void barPatchesMatchesInsteadOfScanningAgain();

private:
    // Sets the Aa, ab and .* toggles.
    void setOptions(bool matchCase, bool word, bool regex);
    void waitForSearch();
    QTextDocument *m_doc = nullptr;
    TextView *m_view = nullptr;
    FindBar *m_bar = nullptr;
    QWidget *m_host = nullptr;
};

void TestFind::init()
{
    m_doc = new QTextDocument;
    m_doc->setDocumentLayout(new DocumentLayout(m_doc));
    m_host = new QWidget;
    m_host->resize(700, 400);
    m_view = new TextView(m_doc, m_host);
    m_view->resize(700, 400);
    m_bar = new FindBar(m_view, m_host);
    m_host->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_host));
    m_host->activateWindow();
}

void TestFind::cleanup()
{
    delete m_host;
    delete m_doc;
}

void TestFind::plainSearchIgnoresCaseByDefault()
{
    m_doc->setPlainText(QStringLiteral("Foo foo FOO"));
    QCOMPARE(search::findAll(m_doc, {QStringLiteral("foo")}).size(), 3);
}

void TestFind::caseAndWholeWord()
{
    m_doc->setPlainText(QStringLiteral("cat Cat category cat"));
    search::Options o{QStringLiteral("cat"), true, false, false};
    QCOMPARE(search::findAll(m_doc, o).size(), 3);
    o.wholeWord = true;
    QCOMPARE(search::findAll(m_doc, o).size(), 2);
}

void TestFind::regexAndScope()
{
    m_doc->setPlainText(QStringLiteral("a1 b22 c333\nd4"));
    search::Options o{QStringLiteral("\\d+"), false, false, true};
    QCOMPARE(search::findAll(m_doc, o).size(), 4);
    // Only the first line.
    QCOMPARE(search::findAll(m_doc, o, 0, 11).size(), 3);
    // Empty matches are skipped, not looped on.
    o.pattern = QStringLiteral("^");
    QCOMPARE(search::findAll(m_doc, o).size(), 0);
}

void TestFind::regexReplacementGroups()
{
    m_doc->setPlainText(QStringLiteral("key = value"));
    search::Options o{QStringLiteral("(\\w+) = (\\w+)"), false, false, true};
    const auto matches = search::findAll(m_doc, o);
    QCOMPARE(matches.size(), 1);
    QCOMPARE(search::replacementFor(m_doc, o, matches.first(), QStringLiteral("$2: $1\\t$&"), false),
             QStringLiteral("value: key\tkey = value"));
}

void TestFind::preserveCase()
{
    m_doc->setPlainText(QStringLiteral("Hello HELLO hello"));
    const search::Options o{QStringLiteral("hello")};
    const auto m = search::findAll(m_doc, o);
    QCOMPARE(m.size(), 3);
    QCOMPARE(search::replacementFor(m_doc, o, m[0], QStringLiteral("world"), true), QStringLiteral("World"));
    QCOMPARE(search::replacementFor(m_doc, o, m[1], QStringLiteral("world"), true), QStringLiteral("WORLD"));
    QCOMPARE(search::replacementFor(m_doc, o, m[2], QStringLiteral("World"), true), QStringLiteral("world"));
}

void TestFind::barSeedsFromSelectionAndCounts()
{
    m_doc->setPlainText(QStringLiteral("alpha beta alpha gamma alpha"));
    QTextCursor c(m_doc);
    c.movePosition(QTextCursor::NextWord);
    c.movePosition(QTextCursor::EndOfWord, QTextCursor::KeepAnchor);
    m_view->setTextCursor(c); // "beta"
    m_bar->open(false);
    QCOMPARE(m_bar->query(), QStringLiteral("beta"));
    QCOMPARE(m_bar->matchCount(), 1);
    m_bar->findField()->clear();
    QTest::keyClicks(m_bar->findField(), QStringLiteral("alpha"));
    // Typing searches once it pauses, then selects the first match at or
    // after the original selection.
    QTRY_COMPARE(m_bar->matchCount(), 3);
    QTRY_COMPARE(m_view->textCursor().selectionStart(), 11);
}

void TestFind::enterCyclesMatches()
{
    m_doc->setPlainText(QStringLiteral("x y x y x"));
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(false);
    QTest::keyClicks(m_bar->findField(), QStringLiteral("x"));
    QTRY_COMPARE(m_bar->currentMatch(), 0);
    QTest::keyClick(m_bar->findField(), Qt::Key_Return);
    QCOMPARE(m_bar->currentMatch(), 1);
    QTest::keyClick(m_bar->findField(), Qt::Key_Return);
    QTest::keyClick(m_bar->findField(), Qt::Key_Return);
    QCOMPARE(m_bar->currentMatch(), 0); // Wrapped.
    QTest::keyClick(m_bar->findField(), Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(m_bar->currentMatch(), 2);
}

void TestFind::replaceOneThenAll()
{
    m_doc->setPlainText(QStringLiteral("a-a-a"));
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(true);
    m_bar->setQuery(QStringLiteral("a"));
    m_bar->replaceField()->setText(QStringLiteral("b"));
    m_bar->findNext(); // Select the first match.
    m_bar->replaceOne();
    QCOMPARE(m_doc->toPlainText(), QStringLiteral("b-a-a"));
    m_bar->replaceAll();
    QCOMPARE(m_doc->toPlainText(), QStringLiteral("b-b-b"));
    QCOMPARE(m_bar->matchCount(), 0);
}

void TestFind::replaceAllIsOneUndoStep()
{
    m_doc->setPlainText(QStringLiteral("1 2 3"));
    m_bar->open(true);
    m_bar->setQuery(QStringLiteral("\\d"));
    QTest::keyClick(m_bar->findField(), Qt::Key_R, Qt::AltModifier); // Regex on.
    m_bar->replaceField()->setText(QStringLiteral("<$0>"));
    m_bar->replaceAll();
    QCOMPARE(m_doc->toPlainText(), QStringLiteral("<1> <2> <3>"));
    m_view->undo();
    QCOMPARE(m_doc->toPlainText(), QStringLiteral("1 2 3"));
}

void TestFind::invalidRegexFlagsField()
{
    m_doc->setPlainText(QStringLiteral("text"));
    m_bar->open(false);
    QTest::keyClick(m_bar->findField(), Qt::Key_R, Qt::AltModifier);
    m_bar->setQuery(QStringLiteral("(unclosed"));
    QCOMPARE(m_bar->matchCount(), 0);
    QCOMPARE(m_bar->findField()->parentWidget()->property("error").toBool(), true);
}

void TestFind::findSelectionWithoutOpeningBar()
{
    m_doc->setPlainText(QStringLiteral("foo bar foo baz foo"));
    // The word under the caret.
    QTextCursor c(m_doc);
    c.setPosition(1);
    m_view->setTextCursor(c);
    m_bar->findSelection(true);
    QVERIFY(!m_bar->isVisible());
    QCOMPARE(m_bar->query(), QStringLiteral("foo"));
    QCOMPARE(m_view->textCursor().selectionStart(), 8);
    QCOMPARE(m_view->textCursor().selectedText(), QStringLiteral("foo"));
    // The selection is now the search text.
    m_bar->findSelection(true);
    QCOMPARE(m_view->textCursor().selectionStart(), 16);
    m_bar->findSelection(true); // Wraps.
    QCOMPARE(m_view->textCursor().selectionStart(), 0);
    m_bar->findSelection(false);
    QCOMPARE(m_view->textCursor().selectionStart(), 16);
    QVERIFY(!m_bar->isVisible());

    // A selected phrase replaces the old query.
    c.setPosition(4);
    c.setPosition(7, QTextCursor::KeepAnchor);
    m_view->setTextCursor(c); // "bar"
    m_bar->findSelection(true);
    QCOMPARE(m_bar->query(), QStringLiteral("bar"));
    QCOMPARE(m_view->textCursor().selectionStart(), 4);

    // With the bar open it keeps showing the results.
    m_bar->open(false);
    c.setPosition(0);
    c.setPosition(3, QTextCursor::KeepAnchor);
    m_view->setTextCursor(c);
    m_bar->findSelection(true);
    QVERIFY(m_bar->isVisible());
    QCOMPARE(m_bar->matchCount(), 3);
    QCOMPARE(m_view->textCursor().selectionStart(), 8);
}

void TestFind::altEnterSelectsAllMatches()
{
    m_doc->setPlainText(QStringLiteral("x y x y x"));
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(false);
    QTest::keyClicks(m_bar->findField(), QStringLiteral("x"));
    QTest::keyClick(m_bar->findField(), Qt::Key_Return, Qt::AltModifier);
    QCOMPARE(m_view->cursorCount(), 3);
    QCOMPARE(m_view->selectedText(), QStringLiteral("x\nx\nx"));
    QVERIFY(m_view->hasFocus());
    QVERIFY(m_bar->isVisible());
    // Typing now replaces every match.
    QTest::keyClicks(m_view, QStringLiteral("z"));
    QCOMPARE(m_doc->toPlainText(), QStringLiteral("z y z y z"));
}

void TestFind::findAllReportsRanges()
{
    using R = search::Range;
    m_doc->setPlainText(QStringLiteral("ab ab\n\nab_ab ab\nxab"));
    QCOMPARE(search::findAll(m_doc, {QStringLiteral("ab")}), (QList<R>{{0, 2}, {3, 5}, {7, 9}, {10, 12}, {13, 15}, {17, 19}}));
    search::Options o{QStringLiteral("ab"), false, true, false};
    // An underscore is not part of a word for QTextDocument.
    QCOMPARE(search::findAll(m_doc, o), (QList<R>{{0, 2}, {3, 5}, {7, 9}, {10, 12}, {13, 15}}));
    // Scope: a match must end inside it.
    QCOMPARE(search::findAll(m_doc, search::Options{QStringLiteral("ab")}, 1, 12), (QList<R>{{3, 5}, {7, 9}, {10, 12}}));
    // Regex: empty matches are skipped and later lines still match.
    o = {QStringLiteral("b*"), false, false, true};
    QCOMPARE(search::findAll(m_doc, o), (QList<R>{{1, 2}, {4, 5}, {8, 9}, {11, 12}, {14, 15}, {18, 19}}));
    // Same matches as QTextDocument::find, which this replaced.
    m_doc->setPlainText(QStringLiteral("Foo foo\u00a0FOO fooo\n\nfoo-foo (foo) f\no"));
    for (const bool word : {false, true}) {
        for (const bool matchCase : {false, true}) {
            for (const QString &pattern : {QStringLiteral("foo"), QStringLiteral("foo ")}) {
                QList<R> expected;
                QTextDocument::FindFlags flags;
                if (word)
                    flags |= QTextDocument::FindWholeWords;
                if (matchCase)
                    flags |= QTextDocument::FindCaseSensitively;
                for (QTextCursor c = m_doc->find(pattern, 0, flags); !c.isNull();
                     c = m_doc->find(pattern, c.selectionEnd(), flags))
                    expected.append({c.selectionStart(), c.selectionEnd()});
                QCOMPARE(search::findAll(m_doc, search::Options{pattern, matchCase, word, false}), expected);
            }
        }
    }
    for (const bool word : {false, true}) {
        for (const QString &pattern : {QStringLiteral("o+"), QStringLiteral("fo*"), QStringLiteral("\\bfoo\\b|^"),
                                       QStringLiteral("f?$")}) {
            QList<R> expected;
            QTextDocument::FindFlags flags = word ? QTextDocument::FindWholeWords : QTextDocument::FindFlags();
            const QRegularExpression re(pattern, QRegularExpression::CaseInsensitiveOption
                                                     | QRegularExpression::UseUnicodePropertiesOption);
            int from = 0;
            while (true) {
                const QTextCursor c = m_doc->find(re, from, flags);
                if (c.isNull())
                    break;
                if (c.hasSelection()) {
                    expected.append({c.selectionStart(), c.selectionEnd()});
                    from = c.selectionEnd();
                } else {
                    from = c.position() + 1;
                }
            }
            QCOMPARE(search::findAll(m_doc, search::Options{pattern, false, word, true}), expected);
        }
    }
    // Matches are capped.
    m_doc->setPlainText(QString(search::maxMatches + 50, QLatin1Char('a')));
    QCOMPARE(search::findAll(m_doc, {QStringLiteral("a")}).size(), search::maxMatches);
}

void TestFind::enterBeforeDebounceUsesTypedQuery()
{
    m_doc->setPlainText(QStringLiteral("x y x y x"));
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(false);
    QTest::keyClicks(m_bar->findField(), QStringLiteral("y"));
    // No wait: Enter must search first, then step past the first match.
    QTest::keyClick(m_bar->findField(), Qt::Key_Return);
    QCOMPARE(m_bar->matchCount(), 2);
    QCOMPARE(m_view->textCursor().selectionStart(), 6);
    QCOMPARE(m_bar->currentMatch(), 1);
}

void TestFind::replaceAllManyMatchesIsOneUndoStep()
{
    QStringList lines;
    for (int i = 0; i < 3000; ++i)
        lines << QStringLiteral("k%1=v%1 k").arg(i);
    const QString original = lines.join(u'\n');
    m_doc->setPlainText(original);
    m_bar->open(true);
    QTest::keyClick(m_bar->findField(), Qt::Key_R, Qt::AltModifier); // Regex on.
    m_bar->setQuery(QStringLiteral("k(\\d*)"));
    m_bar->replaceField()->setText(QStringLiteral("[$1]"));
    m_bar->replaceAll();
    QVERIFY(m_doc->toPlainText().startsWith(QStringLiteral("[0]=v0 []\n[1]=v1 []")));
    QVERIFY(m_doc->toPlainText().endsWith(QStringLiteral("[2999]=v2999 []")));
    QCOMPARE(m_bar->matchCount(), 0);
    m_view->undo();
    QCOMPARE(m_doc->toPlainText(), original);
}

namespace {

using R = search::Range;

// About `chars` characters of lines in the shapes the search cares about:
// repeated words, empty lines, tabs, no-break spaces, one long line.
QString makeText(int chars)
{
    QString text;
    text.reserve(chars + 200);
    int n = 0;
    while (text.size() < chars) {
        switch (n % 9) {
        case 0:
            text += QStringLiteral("## Section %1: notes on topic %1\n").arg(n);
            break;
        case 1:
            text += QStringLiteral("The cat and the Hat, the end of the line %1\n").arg(n);
            break;
        case 2:
            text += QLatin1Char('\n');
            break;
        case 3:
            text += QStringLiteral("\tindented section %1 with a category and cat nbsp\n").arg(n);
            break;
        case 4:
            text += QStringLiteral("foo-bar foo_bar FOO bar(baz) k%1=v%1 end\n").arg(n);
            break;
        case 5:
            text += QStringLiteral("été Café café 中文 %1 end\n").arg(n);
            break;
        case 6:
            if (n % 450 == 6)
                text += QString(3000, QLatin1Char('x')) + QStringLiteral(" the end\n");
            else
                text += QStringLiteral("plain words only %1\n").arg(n);
            break;
        case 7:
            text += QStringLiteral("a line with a separator the %1\n").arg(n);
            break;
        default:
            text += QStringLiteral("last line of the group %1\n").arg(n);
            break;
        }
        ++n;
    }
    return text;
}

struct Combo
{
    const char *pattern;
    bool matchCase;
    bool word;
    bool regex;
};

const Combo combos[] = {
    {"section", false, false, false},
    {"Section", true, false, false},
    {"the", false, true, false},
    {"cat", true, true, false},
    {"zzzz-not-there", false, false, false},
    {"café", false, false, false},
    {"section \\d+", false, false, true},
    {"\\bthe\\b", false, false, true},
    {"^#+ ", false, false, true},
    {"end$", false, false, true},
    {"(foo|bar)+", false, true, true},
    {"line\\n", false, false, true},
    {"x{5,}", false, false, true},
    {"t\\w*", true, true, true},
    {"b*", false, false, true},
};

} // namespace

void TestFind::setOptions(bool matchCase, bool word, bool regex)
{
    for (QToolButton *button : m_bar->findChildren<QToolButton *>(QStringLiteral("FindOption"))) {
        if (button->text() == QLatin1String("Aa"))
            button->setChecked(matchCase);
        else if (button->text() == QLatin1String("ab"))
            button->setChecked(word);
        else if (button->text() == QLatin1String(".*"))
            button->setChecked(regex);
    }
}

void TestFind::waitForSearch()
{
    QTRY_VERIFY_WITH_TIMEOUT(!m_bar->isSearching(), 30000);
}

void TestFind::textSnapshotSearchMatchesDocumentSearch()
{
    // A document with a table: its cells and frame boundaries are blocks too.
    m_doc->setPlainText(makeText(20000));
    QTextCursor cursor(m_doc);
    cursor.setPosition(500);
    QTextTable *table = cursor.insertTable(3, 3);
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column)
            table->cellAt(row, column).firstCursorPosition().insertText(QStringLiteral("the cell %1 %2").arg(row).arg(column));
    }
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("\nlast the"));
    const QString raw = m_doc->toRawText();
    QCOMPARE(raw.size(), m_doc->characterCount() - 1);
    for (const Combo &c : combos) {
        const search::Options options{QString::fromUtf8(c.pattern), c.matchCase, c.word, c.regex};
        const search::Compiled compiled(options);
        for (const QList<int> &scope :
             {QList<int>{-1, -1}, QList<int>{0, 700}, QList<int>{650, 9000}, QList<int>{19000, -1}}) {
            const QList<R> expected = search::findAll(m_doc, compiled, scope[0], scope[1]);
            QVERIFY2(search::findAllInText(raw, compiled, scope[0], scope[1]) == expected, c.pattern);
        }
    }
    // A set flag stops the scan.
    std::atomic<bool> cancel{true};
    QVERIFY(search::findAllInText(raw, search::Compiled(search::Options{QStringLiteral("the")}), -1, -1, &cancel)
                .isEmpty());
}

void TestFind::bigDocumentsSearchOffTheGuiThread_data()
{
    QTest::addColumn<int>("chars");
    QTest::newRow("1 MB") << 1000000;
    QTest::newRow("10 MB") << 10000000;
}

void TestFind::bigDocumentsSearchOffTheGuiThread()
{
    QFETCH(int, chars);
    m_doc->setPlainText(makeText(chars));
    for (const Combo &c : combos) {
        m_bar->close();
        m_view->setTextCursor(QTextCursor(m_doc));
        m_bar->open(false);
        waitForSearch();
        setOptions(c.matchCase, c.word, c.regex);
        waitForSearch();
        const search::Options options{QString::fromUtf8(c.pattern), c.matchCase, c.word, c.regex};
        const QList<R> expected = search::findAll(m_doc, options);
        m_bar->setQuery(options.pattern);
        // The search runs on a worker; the GUI thread is free meanwhile.
        QVERIFY2(m_bar->isSearching(), c.pattern);
        waitForSearch();
        QVERIFY2(m_bar->matchCount() == expected.size(), c.pattern);
        // The current match is the first at or after the caret.
        QCOMPARE(m_bar->currentMatch(), expected.isEmpty() ? -1 : 0);
        if (expected.size() > 1) {
            m_bar->findNext();
            QVERIFY(!m_bar->isSearching());
            QCOMPARE(m_view->textCursor().selectionStart(), expected[0].start);
            QCOMPARE(m_view->textCursor().selectionEnd(), expected[0].end);
            m_bar->findNext();
            QCOMPARE(m_view->textCursor().selectionStart(), expected[1].start);
            m_bar->findPrevious();
            m_bar->findPrevious(); // Wraps to the last.
            QCOMPARE(m_view->textCursor().selectionStart(), expected.last().start);
        }
    }
}

void TestFind::staleResultsAreDropped()
{
    const QString text = makeText(1000000);
    m_doc->setPlainText(text);
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(false);
    const search::Options section{QStringLiteral("section")};
    const QList<R> sections = search::findAll(m_doc, section);
    QVERIFY(!sections.isEmpty());

    // A newer query replaces a search in flight.
    m_bar->setQuery(QStringLiteral("cat"));
    QVERIFY(m_bar->isSearching());
    m_bar->setQuery(QStringLiteral("section"));
    waitForSearch();
    QCOMPARE(m_bar->matchCount(), int(sections.size()));

    // So does typing: only the query that was last typed is searched for.
    m_bar->findField()->clear();
    QTest::keyClicks(m_bar->findField(), QStringLiteral("cat"));
    QTest::qWait(150); // The debounce fires and the search starts.
    QTest::keyClicks(m_bar->findField(), QStringLiteral("egory"));
    QTest::qWait(150);
    m_bar->findField()->clear();
    QTest::keyClicks(m_bar->findField(), QStringLiteral("section"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_bar->isSearching() && m_bar->matchCount() == sections.size(), 30000);
    QTest::qWait(300); // Nothing late replaces it.
    QCOMPARE(m_bar->matchCount(), int(sections.size()));

    // An edit makes the search of the old text useless: its matches are never
    // shown, even though its worker may finish later.
    m_bar->setQuery(QStringLiteral("section"));
    QVERIFY(m_bar->isSearching());
    m_doc->setPlainText(QString(text).replace(QLatin1String("section"), QLatin1String("sektion"), Qt::CaseInsensitive));
    QVERIFY(!m_bar->isSearching());
    QCOMPARE(m_bar->matchCount(), int(sections.size())); // The old ones stay until the new search ends.
    QTRY_COMPARE_WITH_TIMEOUT(m_bar->matchCount(), 0, 30000);
    QTest::qWait(300);
    QCOMPARE(m_bar->matchCount(), 0);

    // An edit that moves the matches.
    m_doc->setPlainText(text);
    QTRY_COMPARE_WITH_TIMEOUT(m_bar->matchCount(), int(sections.size()), 30000);
    QTextCursor edit(m_doc);
    edit.insertText(QStringLiteral("section section\n"));
    QTRY_COMPARE_WITH_TIMEOUT(m_bar->matchCount(), int(sections.size()) + 2, 30000);
    waitForSearch();
    QCOMPARE(m_bar->matchCount(), int(search::findAll(m_doc, section).size()));
}

void TestFind::closingCancelsTheSearch()
{
    m_doc->setPlainText(makeText(1000000));
    QTextCursor caret(m_doc);
    caret.setPosition(10);
    m_view->setTextCursor(caret);
    m_bar->open(false);
    m_bar->setQuery(QStringLiteral("section"));
    QVERIFY(m_bar->isSearching());
    // Navigation waiting for the search goes with it.
    m_bar->findNext();
    m_bar->close();
    QVERIFY(!m_bar->isSearching());
    QTest::qWait(500);
    QCOMPARE(m_bar->matchCount(), 0);
    QCOMPARE(m_view->textCursor().position(), 10);
    QVERIFY(!m_view->textCursor().hasSelection());

    // The bar searches again when it is reopened.
    m_bar->open(false);
    waitForSearch();
    QVERIFY(m_bar->matchCount() > 0);

    // Deleting the bar with a search in flight is harmless.
    m_bar->setQuery(QStringLiteral("the"));
    QVERIFY(m_bar->isSearching());
    delete m_bar;
    m_bar = nullptr;
    QTest::qWait(500);
}

void TestFind::navigationWaitsForTheSearch()
{
    m_doc->setPlainText(makeText(1000000));
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(false);
    // Enter right after typing, as in enterBeforeDebounceUsesTypedQuery: the
    // search selects the first match and Enter then steps to the second.
    QTest::keyClicks(m_bar->findField(), QStringLiteral("cat"));
    QTest::keyClick(m_bar->findField(), Qt::Key_Return);
    QVERIFY(m_bar->isSearching());
    QVERIFY(!m_view->textCursor().hasSelection()); // Waiting, not blocking.
    waitForSearch();
    const QList<R> cats = search::findAll(m_doc, search::Options{QStringLiteral("cat")});
    QCOMPARE(m_bar->matchCount(), int(cats.size()));
    QCOMPARE(m_view->textCursor().selectionStart(), cats[1].start);
    QCOMPARE(m_bar->currentMatch(), 1);

    // Several steps queued behind one search all happen, in order.
    setOptions(false, true, false);
    waitForSearch();
    const QList<R> words = search::findAll(m_doc, search::Options{QStringLiteral("the"), false, true, false});
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->close();
    m_bar->open(false);
    m_bar->setQuery(QStringLiteral("the"));
    QVERIFY(m_bar->isSearching());
    m_bar->findNext();
    m_bar->findNext();
    m_bar->findNext();
    m_bar->findPrevious();
    QVERIFY(!m_view->textCursor().hasSelection());
    waitForSearch();
    QCOMPARE(m_view->textCursor().selectionStart(), words[1].start);

    // Replace waits too, then moves on to the next match.
    setOptions(false, false, false);
    waitForSearch();
    m_bar->close();
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(true);
    m_bar->setQuery(QStringLiteral("cat"));
    m_bar->replaceField()->setText(QStringLiteral("dog"));
    waitForSearch();
    m_bar->findNext(); // Selects the first.
    QCOMPARE(m_view->textCursor().selectionStart(), cats[0].start);
    m_bar->setQuery(QStringLiteral("cat")); // A search in flight again.
    QVERIFY(m_bar->isSearching());
    m_bar->replaceOne();
    waitForSearch();
    const QString after = m_doc->toPlainText();
    QCOMPARE(after.count(QLatin1String("dog")), 1);
    QCOMPARE(after.count(QLatin1String("cat"), Qt::CaseInsensitive), int(cats.size()) - 1);
    QCOMPARE(m_view->textCursor().selectionStart(), cats[1].start);
}

void TestFind::replaceAllWaitsForTheSearch()
{
    const QString original = makeText(1000000).replace(QChar(0x00a0), QLatin1Char(' ')).replace(QChar(0x2028), QLatin1Char(' '));
    m_doc->setPlainText(original);
    m_bar->open(true);
    m_bar->replaceField()->setText(QStringLiteral("<S>"));
    m_bar->setQuery(QStringLiteral("section"));
    QVERIFY(m_bar->isSearching());
    m_bar->replaceAll();
    QVERIFY(m_doc->toPlainText() == original); // Not yet.
    waitForSearch();
    const QString expected = QString(original).replace(QLatin1String("section"), QLatin1String("<S>"), Qt::CaseInsensitive);
    QVERIFY(m_doc->toPlainText() == expected);
    m_view->undo();
    QVERIFY(m_doc->toPlainText() == original);

    // Regex groups, with the replacement computed from the original text.
    setOptions(false, false, true);
    waitForSearch();
    m_bar->setQuery(QStringLiteral("(k)(\\d+)=v(\\d+)"));
    m_bar->replaceField()->setText(QStringLiteral("$2:$1:$3"));
    m_bar->replaceAll();
    waitForSearch();
    const QString regexExpected = QString(original).replace(QRegularExpression(QStringLiteral("(k)(\\d+)=v(\\d+)")), QStringLiteral("\\2:\\1:\\3"));
    QVERIFY(m_doc->toPlainText() == regexExpected);
}

// The match list stops at search::maxMatches; one press of Replace All must
// not (VS Code's does not).
void TestFind::replaceAllReplacesBeyondTheMatchCap_data()
{
    QTest::addColumn<int>("lines");
    QTest::addColumn<bool>("regex");
    QTest::addColumn<bool>("inSelection");
    // 40,000 short lines are searched on the GUI thread, 60,000 longer ones on a worker.
    QTest::newRow("small") << 40000 << false << false;
    QTest::newRow("small regex") << 40000 << true << false;
    QTest::newRow("big") << 60000 << false << false;
    QTest::newRow("big regex captures") << 60000 << true << false;
    QTest::newRow("big in selection") << 60000 << true << true;
}

void TestFind::replaceAllReplacesBeyondTheMatchCap()
{
    QFETCH(int, lines);
    QFETCH(bool, regex);
    QFETCH(bool, inSelection);
    const bool big = lines > 50000;
    QStringList text;
    text.reserve(lines);
    for (int i = 0; i < lines; ++i)
        text << (big ? QStringLiteral("foo bar %1").arg(i) : QStringLiteral("foo%1").arg(i % 10));
    const QString original = text.join(u'\n');
    m_doc->setPlainText(original);
    QVERIFY(lines > search::maxMatches);
    QCOMPARE(big, m_doc->characterCount() > 256 * 1024);

    // In selection: all but the first and the last line, still far more than the cap.
    int from = 0;
    int to = int(original.size());
    if (inSelection) {
        from = int(original.indexOf(u'\n')) + 1;
        to = int(original.lastIndexOf(u'\n'));
        QTextCursor scope(m_doc);
        scope.setPosition(from);
        scope.setPosition(to, QTextCursor::KeepAnchor);
        m_view->setTextCursor(scope);
    }
    m_bar->open(true);
    const QString pattern = regex ? QStringLiteral("(foo) (bar)? ?(\\d+)|foo(\\d)") : QStringLiteral("foo");
    if (regex)
        setOptions(false, false, true);
    if (inSelection) {
        for (QToolButton *button : m_bar->findChildren<QToolButton *>()) {
            if (button->toolTip() == QLatin1String("Find in Selection"))
                button->setChecked(true);
        }
    }
    m_bar->setQuery(pattern);
    m_bar->replaceField()->setText(regex ? QStringLiteral("$3$4:$2") : QStringLiteral("quux"));
    waitForSearch();
    QCOMPARE(m_bar->matchCount(), search::maxMatches); // The list stays capped.
    m_bar->replaceAll();
    waitForSearch();

    const auto replaced = [&](QString part) {
        return regex ? part.replace(QRegularExpression(pattern), QStringLiteral("\\3\\4:\\2"))
                     : part.replace(QLatin1String("foo"), QLatin1String("quux"), Qt::CaseInsensitive);
    };
    const QString expected = original.left(from) + replaced(original.mid(from, to - from)) + original.mid(to);
    QVERIFY(m_doc->toPlainText() == expected);
    QVERIFY(inSelection || !m_doc->toPlainText().contains(QLatin1String("foo")));
    // One press, one undo step.
    m_view->undo();
    QVERIFY(m_doc->toPlainText() == original);
    m_view->redo();
    QVERIFY(m_doc->toPlainText() == expected);
}

void TestFind::catastrophicRegexKeepsTheGuiResponsive()
{
    // (a+)+$ backtracks exponentially on a line of a's ending in something
    // else. PCRE gives up on each such line after ten million steps (about 30
    // ms), so many of them make a search of seconds.
    QString text = makeText(300000);
    for (int i = 0; i < 200; ++i)
        text += QString(30, QLatin1Char('a')) + QStringLiteral("!\n");
    m_doc->setPlainText(text);
    m_view->setTextCursor(QTextCursor(m_doc));
    m_bar->open(false);
    setOptions(false, false, true);
    waitForSearch();

    // The GUI thread is to go on while the search runs on another. A busy
    // machine can keep it from running for hundreds of milliseconds whatever
    // the program does, so a gap on the clock says little: what is measured
    // is the longest stretch the thread itself worked between two ticks (a
    // search on this thread would use all of it). The clock is read as well,
    // for the message.
    double longestWork = 0;
    qint64 longestGap = 0;
    int ticks = 0;
    QElapsedTimer sinceTick;
    sinceTick.start();
    double cpuAtTick = threadCpuMs();
    QTimer ticker;
    ticker.setInterval(5);
    connect(&ticker, &QTimer::timeout, this, [&] {
        const double cpu = threadCpuMs();
        longestWork = qMax(longestWork, cpu - cpuAtTick);
        cpuAtTick = cpu;
        longestGap = qMax(longestGap, sinceTick.restart());
        ++ticks;
    });
    ticker.start();

    QElapsedTimer total;
    total.start();
    const double cpuAtStart = threadCpuMs();
    m_bar->setQuery(QStringLiteral("(a+)+$"));
    QVERIFY(m_bar->isSearching());
    // Starting it does not wait for it.
    QVERIFY2(threadCpuMs() - cpuAtStart < 100, qPrintable(QString::number(threadCpuMs() - cpuAtStart)));
    const QLabel *count = m_bar->findChild<QLabel *>(QStringLiteral("FindCount"));
    bool sawBusy = false;
    // Given up on once the search has used a minute of processor time (it
    // needs some seconds): on a busy machine its thread can wait for a core
    // for minutes on the clock.
    const double processCpuAtStart = processCpuMs();
    while (m_bar->isSearching() && processCpuMs() - processCpuAtStart < 60000) {
        QTest::qWait(10);
        sawBusy = sawBusy || count->text() == QStringLiteral("…");
    }
    ticker.stop();
    QVERIFY2(!m_bar->isSearching(), qPrintable(QStringLiteral("still searching after %1 ms of processor time, %2 ms")
                                                   .arg(processCpuMs() - processCpuAtStart)
                                                   .arg(total.elapsed())));
    // The search took long, the GUI thread went on, and the counter said so.
    const qint64 slowSearchMs = total.elapsed();
    QVERIFY2(slowSearchMs > 500, qPrintable(QString::number(slowSearchMs)));
    // The GUI thread went on ticking (on the clock, generously: a busy
    // machine can keep it from running for a while whatever the program
    // does; how long it worked between ticks is checked below).
    QVERIFY2(ticks > slowSearchMs / 500, qPrintable(QStringLiteral("%1 ticks in %2 ms").arg(ticks).arg(slowSearchMs)));
    QVERIFY2(longestWork < 150,
             qPrintable(QStringLiteral("worked %1 ms (waited %2 ms) between ticks").arg(longestWork).arg(longestGap)));
    QVERIFY(sawBusy);

    // A new query does not wait for the slow one: it is cancelled between lines.
    total.restart();
    m_bar->setQuery(QStringLiteral("(a+)+$"));
    QVERIFY(m_bar->isSearching());
    m_bar->setQuery(QStringLiteral("section"));
    waitForSearch();
    // (On a busy machine in proportion to the search it replaced, which it
    // did not wait for.)
    QVERIFY2(total.elapsed() < qMax<qint64>(1500, slowSearchMs / 4), qPrintable(QString::number(total.elapsed())));
    QVERIFY(m_bar->matchCount() > 0);
    QVERIFY(count->text() != QStringLiteral("…"));
}

// Keep tests away from the user's settings file.
static void useTestSettings()
{
    static QTemporaryDir dir;
    vn::Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}
Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

void TestFind::patchedMatchesEqualAFullSearch()
{
    const QStringList pieces = {QStringLiteral("a"),   QStringLiteral("ab"),  QStringLiteral("the "), QStringLiteral(" "),
                                QStringLiteral("\n"),  QStringLiteral("\n\n"), QStringLiteral("Thé"), QStringLiteral("foo bar"),
                                QStringLiteral("x1"),  QStringLiteral("\u00a0"), QStringLiteral("end"), QStringLiteral("a b a")};
    const Combo patterns[] = {
        {"a", false, false, false},      {"the", false, true, false}, {"ab", true, false, false},
        {"a b", false, false, false},    {"\\bthe\\b", false, false, true}, {"^a", false, false, true},
        {"end$", false, false, true},    {"a+b?", false, false, true}, {"(foo|bar)+", false, true, true},
        {"x\\d", false, false, true},     {"\\s$", false, false, true}, {"", false, false, false},
    };
    QRandomGenerator rng(12345);
    int patched = 0;
    int refused = 0;
    for (const Combo &c : patterns) {
        const search::Compiled query(search::Options{QString::fromUtf8(c.pattern), c.matchCase, c.word, c.regex});
        QTextDocument doc;
        doc.setDocumentLayout(new DocumentLayout(&doc)); // (No layout, no change notices.)
        QString start;
        for (int i = 0; i < 60; ++i)
            start += pieces.at(int(rng.bounded(quint32(pieces.size()))));
        doc.setPlainText(start);
        QList<R> matches = search::findAll(&doc, query);
        struct Change { int pos, removed, added; };
        QList<Change> changes;
        connect(&doc, &QTextDocument::contentsChange, &doc, [&](int pos, int removed, int added) {
            changes.append({pos, removed, added});
        });
        for (int step = 0; step < 400; ++step) {
            QTextCursor cursor(&doc);
            const int size = doc.characterCount() - 1;
            const int a = int(rng.bounded(quint32(size + 1)));
            const int b = qMin(size, a + int(rng.bounded(quint32(8))));
            cursor.setPosition(a);
            cursor.setPosition(b, QTextCursor::KeepAnchor);
            changes.clear();
            switch (rng.bounded(3u)) {
            case 0:
                cursor.removeSelectedText();
                break;
            case 1:
                cursor.insertText(pieces.at(int(rng.bounded(quint32(pieces.size())))));
                break;
            default:
                cursor.insertText(pieces.at(int(rng.bounded(quint32(pieces.size())))) + pieces.at(int(rng.bounded(quint32(pieces.size())))));
                break;
            }
            bool ok = changes.size() == 1;
            QList<R> next = matches;
            for (const Change &change : std::as_const(changes)) {
                if (!ok)
                    break;
                ok = search::patchMatches(&doc, query, next, change.pos, change.removed, change.added);
            }
            const QList<R> expected = search::findAll(&doc, query);
            if (ok) {
                ++patched;
                QVERIFY2(next == expected, qPrintable(QStringLiteral("pattern '%1' step %2").arg(QString::fromUtf8(c.pattern)).arg(step)));
            } else {
                ++refused;
            }
            matches = expected;
        }
    }
    // Nearly every edit is patched; the empty pattern is always refused.
    QVERIFY2(patched > refused * 5, qPrintable(QStringLiteral("%1 patched, %2 refused").arg(patched).arg(refused)));
    // Patterns that could mean several lines, and a cut-off result, are refused.
    QTextDocument doc;
    doc.setPlainText(QStringLiteral("a\nb\na"));
    QList<R> matches = search::findAll(&doc, search::Options{QStringLiteral("a")});
    QVERIFY(!search::patchMatches(&doc, search::Compiled(search::Options{QStringLiteral("a\\nb"), false, false, true}),
                                  matches, 0, 0, 1));
    QVERIFY(!search::patchMatches(&doc, search::Compiled(search::Options{QStringLiteral("(?s)a.b"), false, false, true}),
                                  matches, 0, 0, 1));
    QVERIFY(!search::patchMatches(&doc, search::Compiled(search::Options{QStringLiteral("a")}), matches, 0, 0, 1, 2));
}

void TestFind::barPatchesMatchesInsteadOfScanningAgain()
{
    m_doc->setPlainText(makeText(300000));
    m_bar->open(false);
    m_bar->setQuery(QStringLiteral("the"));
    waitForSearch();
    QTRY_VERIFY(m_bar->matchCount() > 0);
    const int fullBefore = m_bar->fullSearches();
    int fullChecks = 0;
    QRandomGenerator rng(7);
    QElapsedTimer timer;
    qint64 patchedNs = 0;
    for (int i = 0; i < 40; ++i) {
        QTextCursor cursor(m_doc);
        cursor.setPosition(1000 + int(rng.bounded(200000u)));
        timer.start();
        if (i % 3 == 0)
            cursor.insertText(QStringLiteral("\nthe new the line\n"));
        else if (i % 3 == 1)
            cursor.insertText(QStringLiteral("the"));
        else
            cursor.deleteChar();
        // The search of a finished typing pause (which a busy machine can
        // be late with: the number of the current match is its doing).
        QTest::qWait(200);
        QTRY_VERIFY(!m_bar->searchPending());
        QCOMPARE(m_bar->matchCount(), int(search::findAll(m_doc, search::Options{QStringLiteral("the")}).size()));
        patchedNs += timer.nsecsElapsed();
        QVERIFY(!m_bar->isSearching());
        // What the bar shows equals what a search of the whole text shows.
        const int count = m_bar->matchCount();
        const int current = m_bar->currentMatch();
        const int fullBeforeCheck = m_bar->fullSearches();
        m_bar->searchAgainInFull();
        waitForSearch();
        QVERIFY(m_bar->fullSearches() > fullBeforeCheck);
        QCOMPARE(count, m_bar->matchCount());
        QCOMPARE(current, m_bar->currentMatch());
        ++fullChecks;
    }
    // Every search after the first was the check's own: the edits made none.
    QCOMPARE(m_bar->fullSearches(), fullBefore + fullChecks);
    Q_UNUSED(patchedNs);
    // The work of one edit: the line it touched against the whole text.
    {
        const search::Compiled query(search::Options{QStringLiteral("the")});
        QList<R> matches = search::findAll(m_doc, query);
        QElapsedTimer clock;
        clock.start();
        const QList<R> full = search::findAll(m_doc, query);
        const qint64 fullNs = clock.nsecsElapsed();
        QTextCursor cursor(m_doc);
        cursor.setPosition(150000);
        cursor.insertText(QStringLiteral("the"));
        clock.restart();
        QVERIFY(search::patchMatches(m_doc, query, matches, 150000, 0, 3));
        const qint64 patchNs = clock.nsecsElapsed();
        QCOMPARE(matches, search::findAll(m_doc, query));
        qInfo() << "300 KB text: full search" << fullNs / 1000 << "us, patch of one line" << patchNs / 1000 << "us";
    }
    // A changed pattern still searches everything.
    m_bar->setQuery(QStringLiteral("cat"));
    waitForSearch();
    QVERIFY(m_bar->fullSearches() > fullBefore);
    QCOMPARE(m_bar->matchCount(), int(search::findAll(m_doc, search::Options{QStringLiteral("cat")}).size()));
}

QTEST_MAIN(TestFind)
#include "test_find.moc"
