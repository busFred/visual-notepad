// Syntax highlighting in slices (Highlighter): big texts are coloured a few
// milliseconds at a time, the lines on screen first, and end up exactly as
// colouring everything at once leaves them, edits made meanwhile included.
#include "DocumentTab.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "editor/Highlighter.h"
#include "editor/TextView.h"

#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Format>
#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/Theme>

#include <QApplication>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>

#include <memory>

using vn::DocumentTab;
using vn::TextFile;

namespace {

using Formats = QList<QList<QTextLayout::FormatRange>>;

Formats formatsOf(QTextDocument *doc)
{
    Formats all;
    for (QTextBlock block = doc->begin(); block.isValid(); block = block.next())
        all.append(block.layout()->formats());
    return all;
}

bool coloured(QTextDocument *doc, int line)
{
    return !doc->findBlockByNumber(line).layout()->formats().isEmpty();
}

// The last line with text (empty lines have no colours either way).
int lastTextLine(QTextDocument *doc)
{
    QTextBlock block = doc->lastBlock();
    while (block.isValid() && block.text().isEmpty())
        block = block.previous();
    return block.blockNumber();
}

// Markdown with code blocks, whose fences change how every following line is
// coloured; about `bytes` long.
QByteArray markdown(qsizetype bytes)
{
    QByteArray out;
    for (int i = 0; out.size() < bytes; ++i) {
        out += "## Section " + QByteArray::number(i) + "\n\nSome *emphasis*, **strong** and `code`, a [link](https://e.com/"
               + QByteArray::number(i) + ").\n\n```cpp\nint f" + QByteArray::number(i)
               + "() { return 1; } // comment\n```\n\n- item\n> quote\n\n";
    }
    return out;
}

// C++ with block comments; lines long enough that 4 MB stays under the
// line limit for highlighting.
QByteArray cpp(qsizetype bytes)
{
    QByteArray out;
    for (int i = 0; out.size() < bytes; ++i)
        out += "int f" + QByteArray::number(i) + "(int x, int y) { return x * 2 + y; } // twice the first plus the second\n"
               "const char *s" + QByteArray::number(i) + " = \"a string literal\"; /* a block comment */\n\n";
    return out;
}

void typeAt(QTextDocument *doc, int line, const QString &text)
{
    QTextCursor cursor(doc->findBlockByNumber(line));
    cursor.insertText(text);
}

} // namespace

class TestHighlighting : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void smallTextsColourAtOnce();
    void bigTextsColourInSlices();
    void visibleLinesComeFirst();
    void editsWhileColouringEndAsAtOnce();
    void editsOnABusyMachineEndAsAtOnce();
    void bigEditsColourInSlices();
    void colouringIsNotAnEdit();
    void languageChangeColoursInSlices();
    void longLinesColourTheirStart();
    void noDefinitionColoursNothing();
    void uncolouredLinesKeepNoLayout();
    void plainTextKeepsItsColour();
    void closingWhileColouringIsSafe();
    void firstUseOfADefinitionWaitsForThePaint();
    void firstUseWithoutAPaintStillColours();
    void visualOnlyFilesDoNotColourUntilTheSourceShows();
    void caretsFarApartColourOnlyTheirLines();

private:
    QString write(const QString &name, const QByteArray &content);
    // The formats a file's text gets when it is all coloured at once.
    Formats atOnce(const QString &path, const QString &language = {});
    Formats atOnce(QTextDocument *doc, const QString &name, const QString &language = {});
    static void finish(TextFile *file);

    QTemporaryDir m_dir;
};

void TestHighlighting::initTestCase()
{
    QVERIFY(m_dir.isValid());
    vn::theme::apply(*qApp);
}

void TestHighlighting::init()
{
    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("source"));
    TextFile::setHighlightInSlices(true);
}

void TestHighlighting::cleanup()
{
    TextFile::setHighlightInSlices(false);
    vn::Settings::instance().reset(vn::key::defaultMode);
}

QString TestHighlighting::write(const QString &name, const QByteArray &content)
{
    const QString path = m_dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return path;
}

Formats TestHighlighting::atOnce(const QString &path, const QString &language)
{
    TextFile::setHighlightInSlices(false);
    const auto restore = qScopeGuard([] { TextFile::setHighlightInSlices(true); });
    DocumentTab tab;
    if (!tab.load(path))
        return {};
    if (!language.isEmpty())
        tab.setLanguage(language);
    return formatsOf(tab.document());
}

Formats TestHighlighting::atOnce(QTextDocument *doc, const QString &name, const QString &language)
{
    QString text = doc->toRawText();
    text.replace(QChar::ParagraphSeparator, u'\n');
    return atOnce(write(name, text.toUtf8()), language);
}

void TestHighlighting::finish(TextFile *file)
{
    QTRY_VERIFY_WITH_TIMEOUT(!file->isHighlightPending(), 30000);
}

// Small texts are coloured completely right away, as without slicing.
void TestHighlighting::smallTextsColourAtOnce()
{
    const QString path = write(QStringLiteral("small.md"), markdown(vn::Highlighter::slicedFromChars / 2));
    const Formats expected = atOnce(path);
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QVERIFY(tab.file()->isHighlighting());
    QVERIFY(!tab.file()->isHighlightPending());
    QCOMPARE(formatsOf(tab.document()), expected);
}

// A big text starts with its top coloured and the rest uncoloured, and is
// coloured over several turns of the event loop, ending with the formats
// colouring it at once gives.
void TestHighlighting::bigTextsColourInSlices()
{
    const QString path = write(QStringLiteral("big.md"), markdown(1'200'000));
    const Formats expected = atOnce(path);

    DocumentTab tab;
    QVERIFY(tab.load(path));
    QTextDocument *doc = tab.document();
    QVERIFY(tab.file()->isHighlighted());
    QVERIFY(tab.file()->isHighlighting());
    QVERIFY(tab.file()->isHighlightPending());
    QVERIFY(coloured(doc, 0));
    QVERIFY(!coloured(doc, lastTextLine(doc)));
    // One turn of the event loop does a slice, not the rest.
    QApplication::processEvents();
    QVERIFY(tab.file()->isHighlightPending());
    QVERIFY(!coloured(doc, lastTextLine(doc)));

    finish(tab.file());
    const Formats got = formatsOf(doc);
    QCOMPARE(got.size(), expected.size());
    for (int i = 0; i < got.size(); ++i)
        QVERIFY2(got[i] == expected[i], qPrintable(QStringLiteral("block %1").arg(i)));

    // The same when the file is loaded off the GUI thread and a tab comes later.
    auto file = TextFile::create();
    QSignalSpy loaded(file.get(), &TextFile::loadFinished);
    file->loadAsync(path);
    QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 20000);
    DocumentTab late(file);
    QVERIFY(file->isHighlightPending());
    finish(file.get());
    QCOMPARE(formatsOf(late.document()), expected);
}

// Lines on screen are coloured before the pass from the top gets to them.
void TestHighlighting::visibleLinesComeFirst()
{
    const QString path = write(QStringLiteral("scrolled.cpp"), cpp(4'000'000));
    DocumentTab tab;
    tab.resize(800, 600);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    QVERIFY(tab.load(path));
    QTextDocument *doc = tab.document();
    QVERIFY(tab.file()->isHighlighted());
    QVERIFY(doc->blockCount() > 60'000);
    QVERIFY(tab.file()->isHighlightPending());
    tab.sourceView()->scrollToLine(50'000);
    QTRY_VERIFY_WITH_TIMEOUT(coloured(doc, 50'005), 5000);
    QVERIFY(tab.file()->isHighlightPending());
    QVERIFY(!coloured(doc, 40'000));
    // The view shows the colours.
    QVERIFY(!tab.grab().isNull());
    finish(tab.file());
    QCOMPARE(formatsOf(doc), atOnce(path));
}

// Typing behind the pass, ahead of it and on lines coloured ahead of it, and
// opening a construct that changes every line after it: all of it ends as
// if the final text had been coloured at once.
void TestHighlighting::editsWhileColouringEndAsAtOnce()
{
    for (const QString name : {QStringLiteral("edits.md"), QStringLiteral("edits.cpp")}) {
        const bool md = name.endsWith(QLatin1String(".md"));
        const QString path = write(name, md ? markdown(1'200'000) : cpp(1'200'000));
        DocumentTab tab;
        tab.resize(800, 600);
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));
        QVERIFY(tab.load(path));
        QTextDocument *doc = tab.document();
        QVERIFY(tab.file()->isHighlightPending());
        // Coloured ahead of the pass first, then edited there.
        tab.sourceView()->scrollToLine(20'000);
        QTRY_VERIFY_WITH_TIMEOUT(coloured(doc, 20'002), 5000);
        typeAt(doc, 20'001, md ? QStringLiteral("```\n") : QStringLiteral("/* "));
        // Behind the pass, opening a construct that runs to the end.
        typeAt(doc, 2, md ? QStringLiteral("```\n") : QStringLiteral("/* "));
        QApplication::processEvents();
        // Far ahead of it, and a line removed in the middle.
        typeAt(doc, doc->blockCount() - 10, QStringLiteral("tail edit "));
        QTextCursor line(doc->findBlockByNumber(10'000));
        line.select(QTextCursor::BlockUnderCursor);
        line.removeSelectedText();
        finish(tab.file());
        const Formats expected = atOnce(doc, QStringLiteral("expected-") + name);
        const Formats got = formatsOf(doc);
        QCOMPARE(got.size(), expected.size());
        for (int i = 0; i < got.size(); ++i)
            QVERIFY2(got[i] == expected[i], qPrintable(QStringLiteral("%1 block %2").arg(name).arg(i)));
    }
}

// The same on a machine too busy to colour more than a line in a slice, or
// past the lines an edit touched: edits, scrolls and slices at random, the
// pass moved back again and again, by edits at it, behind it, ahead of it and
// around it. (A pass that went on from one place only, or took the line it
// was in for coloured, skipped lines and left them in the wrong colours.)
void TestHighlighting::editsOnABusyMachineEndAsAtOnce()
{
    vn::Highlighter::setSliceBudgetNs(0);
    const auto restore = qScopeGuard([] { vn::Highlighter::setSliceBudgetNs(vn::Highlighter::sliceBudgetNs); });
    for (int seed = 0; seed < 24; ++seed) {
        QRandomGenerator random(seed);
        const bool md = seed % 2;
        const QString name = md ? QStringLiteral("busy.md") : QStringLiteral("busy.cpp");
        const QString path = write(name, md ? markdown(300'000) : cpp(300'000));
        DocumentTab tab;
        tab.resize(800, 600);
        tab.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tab));
        QVERIFY(tab.load(path));
        QTextDocument *doc = tab.document();
        QStringList steps;
        for (int step = 0; step < 12; ++step) {
            const int lines = doc->blockCount();
            switch (random.bounded(6)) {
            case 0: {
                const int turns = random.bounded(40);
                for (int turn = 0; turn < turns; ++turn)
                    QApplication::processEvents();
                steps << QStringLiteral("%1 slices").arg(turns);
                break;
            }
            case 1: {
                const int line = random.bounded(lines);
                tab.sourceView()->scrollToLine(line);
                QApplication::processEvents();
                steps << QStringLiteral("scroll to %1").arg(line);
                break;
            }
            default: {
                // Most near the top, where the pass is.
                const int line = random.bounded(2) ? random.bounded(qMin(lines, 60)) : random.bounded(lines);
                const int kind = random.bounded(4);
                if (kind == 3) {
                    QTextCursor cursor(doc->findBlockByNumber(line));
                    cursor.select(QTextCursor::BlockUnderCursor);
                    cursor.removeSelectedText();
                    steps << QStringLiteral("remove %1").arg(line);
                } else {
                    const QString text = kind == 2 ? QStringLiteral("\n")
                                         : kind == 0 ? (md ? QStringLiteral("```\n") : QStringLiteral("/* "))
                                                     : (md ? QStringLiteral("```") : QStringLiteral(" */"));
                    typeAt(doc, line, text);
                    steps << QStringLiteral("type %1 at %2").arg(text.trimmed().isEmpty() ? QStringLiteral("a line break") : text.trimmed()).arg(line);
                }
            }
            }
        }
        QTRY_VERIFY_WITH_TIMEOUT(!tab.file()->isHighlightPending(), 120000);
        const Formats expected = atOnce(doc, QStringLiteral("expected-") + name);
        const Formats got = formatsOf(doc);
        QCOMPARE(got.size(), expected.size());
        for (int i = 0; i < got.size(); ++i)
            QVERIFY2(got[i] == expected[i], qPrintable(QStringLiteral("%1, seed %2, block %3: %4")
                                                           .arg(name).arg(seed).arg(i).arg(steps.join(QStringLiteral("; ")))));
    }
}

// An edit that brings a big text (a paste, a reload, undoing either) is
// coloured in slices too, from where it starts.
void TestHighlighting::bigEditsColourInSlices()
{
    const QString path = write(QStringLiteral("paste.md"), "# Title\n\nsome text\n");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QTextDocument *doc = tab.document();
    // (The process's first Markdown: reading its rules may take the first
    // slice's time.)
    finish(tab.file());
    QVERIFY(!tab.file()->isHighlightPending());

    QTextCursor end(doc);
    end.movePosition(QTextCursor::End);
    end.insertText(QString::fromUtf8(markdown(1'000'000)));
    QVERIFY(tab.file()->isHighlightPending());
    // The first slice ran with the edit: where it starts is coloured.
    QVERIFY(coloured(doc, 0));
    QVERIFY(coloured(doc, 3)); // "## Section 0"
    QVERIFY(coloured(doc, 5));
    QVERIFY(!coloured(doc, lastTextLine(doc)));
    finish(tab.file());
    QCOMPARE(formatsOf(doc), atOnce(doc, QStringLiteral("pasted.md")));

    doc->undo();
    QCOMPARE(doc->blockCount(), 4);
    QVERIFY(!tab.file()->isHighlightPending());
    QCOMPARE(formatsOf(doc), atOnce(path));
    doc->redo();
    QVERIFY(tab.file()->isHighlightPending());
    finish(tab.file());
    QCOMPARE(formatsOf(doc), atOnce(doc, QStringLiteral("redone.md")));
}

// Colouring changes no text: no change signal while it runs, and the first
// keystroke afterwards reports only itself.
void TestHighlighting::colouringIsNotAnEdit()
{
    const QString path = write(QStringLiteral("quiet.md"), markdown(1'000'000));
    DocumentTab tab;
    QVERIFY(tab.load(path));
    const quint64 serial = tab.file()->changeSerial();
    QSignalSpy textChanged(&tab, &DocumentTab::textChanged);
    QSignalSpy change(tab.document(), &QTextDocument::contentsChange);
    finish(tab.file());
    QCOMPARE(textChanged.size(), 0);
    QCOMPARE(change.size(), 0);
    QCOMPARE(tab.file()->changeSerial(), serial);
    QVERIFY(!tab.isModified());

    QTextCursor(tab.document()).insertText(QStringLiteral("x"));
    QCOMPARE(change.size(), 1);
    QCOMPARE(change.first(), (QVariantList{0, 0, 1}));
    QCOMPARE(tab.file()->changeSerial(), serial + 1);
}

// Another language for a big file colours it again in slices.
void TestHighlighting::languageChangeColoursInSlices()
{
    const QString path = write(QStringLiteral("language.txt"), cpp(1'000'000));
    DocumentTab tab;
    QVERIFY(tab.load(path));
    finish(tab.file());
    tab.setLanguage(QStringLiteral("C++"));
    QVERIFY(tab.file()->isHighlightPending());
    finish(tab.file());
    QCOMPARE(formatsOf(tab.document()), atOnce(path, QStringLiteral("C++")));
}

// Only the start of a very long line is coloured (one call into the
// highlighter that cannot be split); the lines after it are coloured as usual.
void TestHighlighting::longLinesColourTheirStart()
{
    QByteArray json = "[";
    while (json.size() < 3 * vn::Highlighter::maxLineChars)
        json += "{\"key\": \"value\", \"n\": 12},";
    json += "{}]\n{\"next\": true}\n";
    TextFile::setHighlightInSlices(false);
    DocumentTab tab;
    QVERIFY(tab.load(write(QStringLiteral("long.json"), json)));
    const QTextBlock longLine = tab.document()->firstBlock();
    const auto formats = longLine.layout()->formats();
    QVERIFY(!formats.isEmpty());
    int end = 0;
    for (const auto &range : formats)
        end = std::max(end, range.start + range.length);
    QCOMPARE(end, vn::Highlighter::maxLineChars);
    QVERIFY(!longLine.next().layout()->formats().isEmpty());
}

// Plain text (no syntax definition) is left alone: no colours and no block
// state on any line, before and after edits; a definition set later colours
// it, and taking it away again clears the colours.
void TestHighlighting::noDefinitionColoursNothing()
{
    TextFile::setHighlightInSlices(false); // (A definition not used yet would wait for a paint.)
    QTextDocument doc;
    doc.setPlainText(QStringLiteral("int a = 1;\n\nplain text\n"));
    vn::Highlighter highlighter;
    highlighter.setTheme(vn::theme::syntaxTheme());
    highlighter.attach(&doc);
    const auto none = [&doc] {
        for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
            if (block.userData() || !block.layout()->formats().isEmpty())
                return false;
        }
        return true;
    };
    QVERIFY(none());
    typeAt(&doc, 2, QStringLiteral("more "));
    QVERIFY(none());

    highlighter.setDefinition(vn::theme::syntaxRepository().definitionForName(QStringLiteral("C++")));
    QVERIFY(doc.firstBlock().userData());
    QVERIFY(coloured(&doc, 0));
    typeAt(&doc, 2, QStringLiteral("int "));
    QVERIFY(doc.findBlockByNumber(2).userData());

    highlighter.setDefinition(KSyntaxHighlighting::Definition());
    QVERIFY(none());
}

// Reading the colours of a line that has none must not make the document
// keep a text layout for it (one per line ever painted, for ever): they are
// read only from lines the highlighter coloured, which have block state.
void TestHighlighting::uncolouredLinesKeepNoLayout()
{
    TextFile::setHighlightInSlices(false);
    QTextDocument doc;
    doc.setPlainText(QStringLiteral("int a = 1;\nplain\n"));
    vn::Highlighter highlighter;
    highlighter.setTheme(vn::theme::syntaxTheme());
    highlighter.setDefinition(vn::theme::syntaxRepository().definitionForName(QStringLiteral("C++")));
    highlighter.attach(&doc);
    // A line with colours has block state; the empty last line has neither.
    QVERIFY(doc.firstBlock().userData());
    QVERIFY(!doc.firstBlock().layout()->formats().isEmpty());
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        if (!block.layout()->formats().isEmpty())
            QVERIFY(block.userData());
    }
}

// Plain text is no longer coloured by the highlighter, and is drawn in the
// colour the highlighter gave it (the syntax theme's text colour).
void TestHighlighting::plainTextKeepsItsColour()
{
    TextFile::setHighlightInSlices(false);
    DocumentTab tab;
    QVERIFY(tab.load(write(QStringLiteral("plain.txt"), "MMMMMMMM MMMMMMMM\nMMMMMMMM MMMMMMMM\n")));
    QVERIFY(tab.file()->isHighlighting());
    QVERIFY(!coloured(tab.document(), 0));
    tab.resize(400, 200);
    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    // What was drawn is what the view draws with the colour set by hand, and
    // not what it draws with the theme's own text colour.
    const auto drawn = [&tab] { return tab.grab().toImage(); };
    const QImage shown = drawn();
    tab.editor()->setPlainTextColor(KSyntaxHighlighting::Format().textColor(vn::theme::syntaxTheme()));
    QCOMPARE(drawn(), shown);
    tab.editor()->setPlainTextColor(QColor());
    QVERIFY(drawn() != shown);
}

// A tab or file that goes away, or a file that loads again, while slices are
// still to come stops them.
void TestHighlighting::closingWhileColouringIsSafe()
{
    const QString path = write(QStringLiteral("closing.md"), markdown(1'200'000));
    {
        auto tab = std::make_unique<DocumentTab>();
        QVERIFY(tab->load(path));
        QVERIFY(tab->file()->isHighlightPending());
        tab.reset();
        QTest::qWait(30);
    }
    {
        DocumentTab tab;
        QVERIFY(tab.load(path));
        QVERIFY(tab.file()->isHighlightPending());
        tab.setViewMode(DocumentTab::ViewMode::Visual);
        QTest::qWait(10);
        const QString small = write(QStringLiteral("closing-small.md"), "# small\n");
        QVERIFY(tab.load(small));
        QVERIFY(!tab.file()->isHighlightPending());
        QTest::qWait(30);
        QCOMPARE(tab.text(), QStringLiteral("# small\n"));
    }
}

// Loading a syntax definition takes tens of milliseconds (Markdown: 72). The
// first text coloured with one stays uncoloured until the window has painted,
// then gets exactly the colours it gets at once. No other test uses Ruby or
// Lua, so their definitions are cold here.
void TestHighlighting::firstUseOfADefinitionWaitsForThePaint()
{
    const QByteArray ruby = "# comment\nclass Foo\n  def bar(x)\n    \"text #{x}\" + 'more'\n  end\nend\n";
    const QString path = write(QStringLiteral("cold.rb"), ruby);
    DocumentTab tab;
    tab.resize(800, 600);
    // (Waiting for a paint ends by itself after a quarter of a second, which
    // a busy machine can take between the lines below.)
    vn::Highlighter::setFirstPaintWaitMs(600'000);
    const auto restore = qScopeGuard([] { vn::Highlighter::setFirstPaintWaitMs(vn::Highlighter::firstPaintWaitMs); });
    QVERIFY(tab.load(path));
    QTextDocument *doc = tab.document();
    QVERIFY(tab.file()->isHighlighting());
    QVERIFY(tab.file()->isHighlightPending());
    QVERIFY(!coloured(doc, 0));
    // Nothing has painted: still waiting.
    for (int i = 0; i < 3; ++i)
        QApplication::processEvents();
    QVERIFY(tab.file()->isHighlightPending());
    QVERIFY(!coloured(doc, 0));

    tab.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab));
    (void)tab.grab();
    finish(tab.file());
    QVERIFY(coloured(doc, 0));
    QVERIFY(coloured(doc, 1));
    const Formats got = formatsOf(doc);
    QCOMPARE(got, atOnce(path));
    // Warm now: another file of the language colours at once.
    DocumentTab other;
    QVERIFY(other.load(path));
    QVERIFY(!other.file()->isHighlightPending());
    QVERIFY(coloured(other.document(), 0));
}

// If nothing paints (a hidden window, a background tab) the colours come
// anyway, a little later.
void TestHighlighting::firstUseWithoutAPaintStillColours()
{
    const QString path = write(QStringLiteral("cold.lua"), "-- comment\nlocal function f(x)\n  return x .. \"s\"\nend\n");
    DocumentTab tab;
    QVERIFY(tab.load(path));
    QTextDocument *doc = tab.document();
    QVERIFY(tab.file()->isHighlightPending());
    QVERIFY(!coloured(doc, 0));
    QTRY_VERIFY_WITH_TIMEOUT(coloured(doc, 0), 5000);
    finish(tab.file());
    QCOMPARE(formatsOf(doc), atOnce(path));
}

// A file shown only as Visual never loads its definition; the source view
// that comes later colours it.
void TestHighlighting::visualOnlyFilesDoNotColourUntilTheSourceShows()
{
    const QString path = write(QStringLiteral("visual.md"), markdown(20'000));
    const Formats expected = atOnce(path); // In source mode, as init() sets.
    vn::Settings::instance().setValue(vn::key::defaultMode, QStringLiteral("visual"));
    auto file = TextFile::create();
    QVERIFY(file->load(path));
    QVERIFY(!file->isHighlighting());
    DocumentTab tab(file);
    QVERIFY(!file->isHighlighting());
    QVERIFY(!file->isHighlightPending());
    QVERIFY(!coloured(tab.document(), 0));
    tab.setViewMode(DocumentTab::ViewMode::Source);
    QVERIFY(file->isHighlighting());
    finish(file.get());
    QVERIFY(coloured(tab.document(), 0));
    QCOMPARE(formatsOf(tab.document()), expected);
}

// A key pressed with carets on line 1 and line 100,000: the document tells of
// one change from the first to the last, and the lines between must not be
// coloured again for it.
void TestHighlighting::caretsFarApartColourOnlyTheirLines()
{
    TextFile::setHighlightInSlices(false);
    constexpr int lines = 100'001;
    QString text;
    text.reserve(lines * 24);
    for (int i = 0; i < lines; ++i)
        text += QStringLiteral("int a%1 = 1; // line\n").arg(i);
    const auto definition = vn::theme::syntaxRepository().definitionForName(QStringLiteral("C++"));
    QTextDocument doc;
    doc.setDocumentLayout(new vn::DocumentLayout(&doc));
    doc.setPlainText(text);
    vn::Highlighter highlighter;
    highlighter.setTheme(vn::theme::syntaxTheme());
    highlighter.setDefinition(definition);
    highlighter.attach(&doc);
    vn::TextView view(&doc);
    view.resize(600, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    const int lineA = doc.findBlockByNumber(1).position() + 4;
    const int lineB = doc.findBlockByNumber(100'000).position() + 4;
    view.setCaretRanges({{lineA, lineA}, {lineB, lineB}}, 0);
    const qint64 before = highlighter.colouredLines();
    QElapsedTimer clock;
    clock.start();
    QTest::keyClick(&view, Qt::Key_Y);
    const qint64 ms = clock.elapsed();
    const qint64 recoloured = highlighter.colouredLines() - before;
    qInfo() << "carets on lines 1 and 100000: lines coloured" << recoloured << "in" << ms << "ms";
    QVERIFY2(recoloured <= 10, qPrintable(QString::number(recoloured)));
    QCOMPARE(doc.findBlockByNumber(1).text(), QStringLiteral("int ya1 = 1; // line"));
    QCOMPARE(doc.findBlockByNumber(100'000).text(), QStringLiteral("int ya100000 = 1; // line"));

    // A new line and a comment opener at both: the state runs on (as colouring
    // everything again would have it), and the colours are the same.
    view.setCaretRanges({{lineA, lineA}, {lineB, lineB}}, 0);
    QTest::keyClicks(&view, QStringLiteral("/* "));
    QTextDocument fresh;
    fresh.setPlainText(doc.toPlainText());
    vn::Highlighter reference;
    reference.setTheme(vn::theme::syntaxTheme());
    reference.setDefinition(definition);
    reference.attach(&fresh);
    QCOMPARE(formatsOf(&doc), formatsOf(&fresh));
}

QTEST_MAIN(TestHighlighting)
#include "test_highlighting.moc"
