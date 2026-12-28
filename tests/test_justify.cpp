// Justified text: which breaks are taken (Justify.h), and that a rendered
// block set with them behaves as the text it shows (JustifiedText.h).
#include "DocumentTab.h"
#include "Settings.h"
#include "Theme.h"
#include "ThreadCpuTime.h"
#include "editor/DocumentLayout.h"
#include "markdown/BlockRenderer.h"
#include "markdown/Justify.h"
#include "markdown/JustifiedText.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QRandomGenerator>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>

#include <functional>
#include <memory>
#include <optional>

using namespace vn;
using justify::Line;
using justify::Mode;
using justify::Piece;

namespace {

constexpr qreal spaceWidth = 4;

// Text of `words` words, some of which may be divided, some fixed.
std::vector<Piece> randomPieces(QRandomGenerator &random, int words, bool hang = false)
{
    std::vector<Piece> pieces;
    for (int w = 0; w < words; ++w) {
        const bool code = random.bounded(12) == 0;
        const int syllables = code ? 1 : 1 + random.bounded(4);
        for (int s = 0; s < syllables; ++s) {
            Piece piece;
            (code ? piece.fixed : piece.letters) = 10 + random.bounded(200) / 10.0;
            if (s + 1 < syllables) {
                piece.after = Piece::After::Hyphen;
                piece.hyphen = 5;
                piece.hang = hang ? 2.5 : 0;
            } else {
                piece.after = Piece::After::Space;
                piece.space = spaceWidth;
                piece.hang = hang && random.bounded(5) == 0 ? 2 : 0;
            }
            pieces.push_back(piece);
        }
    }
    pieces.back().after = Piece::After::Plain;
    pieces.back().space = pieces.back().hang = 0;
    return pieces;
}

struct Measured
{
    qreal letters = 0;
    qreal fixed = 0;
    int gaps = 0;
};

Measured measured(const std::vector<Piece> &pieces, const Line &line)
{
    Measured m;
    for (int i = line.first; i < line.end; ++i) {
        const Piece &p = pieces[size_t(i)];
        m.letters += p.letters;
        m.fixed += p.fixed;
        if (i + 1 < line.end && p.after == Piece::After::Space) {
            m.letters += p.space;
            ++m.gaps;
        }
    }
    if (pieces[size_t(line.end - 1)].after == Piece::After::Hyphen)
        m.letters += pieces[size_t(line.end - 1)].hyphen;
    return m;
}

const char *prose = "Automatic justification sets every line of a paragraph to the same length. With short lines the "
                    "spaces between words grow until they form white rivers, unless the program may also divide long "
                    "words, considers the paragraph as a whole, and changes the width of the letters imperceptibly. "
                    "Typographical considerations notwithstanding, readability improves considerably.";
const char *marked = "Automatic justification sets every line of a [paragraph with a considerably long link text](https://example.com/a) "
                     "to the same length, with **bold typographical considerations** and `inline_code words` in it. See "
                     "<https://example.com/documentation/typography> for *imperceptible* differences, notwithstanding "
                     "the well-known characteristic interruptions of the recording.";

RenderContext context(Mode mode, qreal width)
{
    RenderContext ctx;
    ctx.font = theme::textFont();
    ctx.codeFont = theme::editorFont();
    ctx.width = width;
    ctx.justify = mode;
    return ctx;
}

std::unique_ptr<RenderedBlock> render(const QString &markdown, const RenderContext &ctx)
{
    const QByteArray utf8 = markdown.toUtf8();
    const rust::Vec<core::Block> blocks = core::blocks(rust::Str(utf8.constData(), utf8.size()),
                                                       core::RenderOptions{false, true, true, true, 1});
    return RenderedBlock::create(blocks.at(0), markdown, ctx);
}

QImage painted(const RenderedBlock &block, qreal width, const RenderedSelection &selection = {})
{
    QImage image(int(width) + 40, int(block.height()) + 4, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    block.paint(painter, QPointF(0, 0), width, selection);
    return image;
}

// The laid-out lines of a block, as [start, end) of its text.
QList<std::pair<int, int>> linesOf(const RenderedBlock &block)
{
    QList<std::pair<int, int>> lines;
    const int length = int(block.renderedText().size());
    for (int at = 0; at < length;) {
        const std::pair<int, int> line = block.lineAt(at);
        lines.append(line);
        if (line.second <= at)
            break;
        // (Past the end of a paragraph.)
        at = line.second + (line.second < length && block.renderedText().at(line.second) == u'\n');
    }
    return lines;
}

// The first line of a block that ends inside a word: the word [from, to),
// divided at `at`; {} if there is none.
struct Divided
{
    int from = 0;
    int at = 0;
    int to = 0;
};
Divided dividedWord(const RenderedBlock &block, int after = 0)
{
    const QString text = block.renderedText();
    for (const auto &[start, end] : linesOf(block)) {
        if (start < after || end < 3 || end >= text.size() || !text.at(end - 1).isLetter() || !text.at(end).isLetter())
            continue;
        Divided word{end, end, end};
        while (word.from > 0 && text.at(word.from - 1).isLetter())
            --word.from;
        while (word.to < text.size() && text.at(word.to).isLetter())
            ++word.to;
        return word;
    }
    return {};
}

int colored(const QImage &image, const QRect &where, const QColor &color)
{
    int count = 0;
    const QRect rect = where & image.rect();
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x)
            count += image.pixelColor(x, y) == color;
    }
    return count;
}

class ProbeView : public VisualView
{
public:
    using VisualView::VisualView;
    using VisualView::caretRect; // (In the viewport; null if it is not on the screen.)
    // Where the letter after `position`, on the row of the first line, is in the viewport.
    QPoint pointAt(int position)
    {
        qreal top = 0, bottom = 0;
        lineBounds(0, &top, &bottom);
        return (renderedBlockOfLine(0)->caretRect(position)->center() + QPointF(textLeft() + 3, top)).toPoint();
    }
};

// A Visual view of a document, shown.
struct Shown
{
    std::unique_ptr<QTextDocument> doc = std::make_unique<QTextDocument>();
    std::unique_ptr<MarkdownModel> model;
    std::unique_ptr<ProbeView> view;

    explicit Shown(const QString &text, int width = 330)
    {
        doc->setDocumentLayout(new DocumentLayout(doc.get()));
        doc->setPlainText(text);
        model = std::make_unique<MarkdownModel>(doc.get());
        view = std::make_unique<ProbeView>(model.get());
        view->resize(width, 900);
        view->show();
        view->activateWindow();
        view->setFocus();
        model->flush();
        view->grab();
    }
    const RenderedBlock &block(int line = 0) const { return *view->renderedBlockOfLine(line); }
    void setCaret(int position, int anchor = -1)
    {
        QTextCursor c(doc.get());
        c.setPosition(anchor < 0 ? position : anchor);
        c.setPosition(position, QTextCursor::KeepAnchor);
        view->setTextCursor(c);
    }
    int caret() const { return view->textCursor().position(); }
};

// Keep tests away from the user's settings file.
void useTestSettings()
{
    static QTemporaryDir dir;
    Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}

} // namespace

Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

class TestJustify : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { theme::apply(*qApp); }
    void init() { Settings::instance().setValue(key::justifyText, QStringLiteral("everywhere")); }
    void linesKeepTheLimits_data();
    void linesKeepTheLimits();
    void aLineThatCannotBeFilledEndsShort();
    void linesAboveAnEditStay();
    void linesDivideNoThirdInARow();
    void theParagraphIsTheBestThereIs();
    void theParagraphIsNoWorseThanTheLines();
    void longParagraphsTakeTimeInProportion();
    void layingOutTakesTimeInProportion();
    void linesReachTheEdge_data();
    void linesReachTheEdge();
    void breaksAreInvisible_data();
    void breaksAreInvisible();
    void whatIsNotJustified_data();
    void whatIsNotJustified();
    void selectionStopsAtTheHyphen();
    void linksGoOnOverABreak();
    void reflowIsAFreshRender();
    void typingInADividedWord();
    void typingKeepsTheLinesAbove();
    void deletingAroundABreak();
    void selectingAndCopyingADividedWord();
    void keysGoOverTheBreaks();
    void theSettingIsAppliedAtOnce();
    void theLockWeighsTheWholeParagraph();
    void onlyColumnsAreJustified();
    void editingInColumns();
    void screenshots();
};

void TestJustify::linesKeepTheLimits_data()
{
    QTest::addColumn<Mode>("mode");
    QTest::newRow("lines") << Mode::Lines;
    QTest::newRow("paragraph") << Mode::Paragraph;
}

void TestJustify::linesKeepTheLimits()
{
    QFETCH(Mode, mode);
    QRandomGenerator random(1);
    int filled = 0, all = 0;
    for (int round = 0; round < 300; ++round) {
        const std::vector<Piece> pieces = randomPieces(random, 5 + random.bounded(80), true);
        const qreal width = 180 + random.bounded(400);
        const std::vector<Line> lines = breakLines(pieces, width, spaceWidth, mode);
        int at = 0;
        for (const Line &line : lines) {
            QCOMPARE(line.first, at);
            QVERIFY(line.end > line.first);
            at = line.end;
            const Measured m = measured(pieces, line);
            const qreal hang = mode == Mode::Paragraph ? pieces[size_t(line.end - 1)].hang : 0;
            QVERIFY(line.stretch >= 98 && line.stretch <= 102);
            const qreal set = m.letters * line.stretch / 100 + m.fixed + m.gaps * line.gap;
            if (line.end == int(pieces.size()) || !line.filled) {
                QCOMPARE(line.stretch, 100);
                QCOMPARE(line.gap, 0);
                QVERIFY(set <= width + hang + 0.02);
            } else {
                QVERIFY2(qAbs(set - width - hang) < 0.51, qPrintable(QString::number(set - width - hang)));
                const qreal space = spaceWidth * line.stretch / 100 + line.gap;
                QVERIFY2(space <= 2 * spaceWidth + 1e-6 && space >= 0.8 * spaceWidth - 1e-6,
                         qPrintable(QString::number(space)));
            }
            filled += line.filled;
            all += line.end < int(pieces.size());
        }
        QCOMPARE(at, int(pieces.size()));
    }
    // (Not vacuous: nearly all of them can be.)
    QVERIFY2(filled > all * 9 / 10, qPrintable(QStringLiteral("%1 of %2").arg(filled).arg(all)));
}

void TestJustify::aLineThatCannotBeFilledEndsShort()
{
    // "aaaa bbbb" and a word that does not fit beside them.
    std::vector<Piece> pieces(3);
    pieces[0].letters = pieces[1].letters = 30;
    pieces[0].space = pieces[1].space = spaceWidth;
    pieces[2].fixed = 95;
    pieces[2].after = Piece::After::Plain;
    for (const Mode mode : {Mode::Lines, Mode::Paragraph}) {
        const std::vector<Line> lines = breakLines(pieces, 100, spaceWidth, mode);
        const std::vector<Line> expected{{0, 2, 100, 0, false}, {2, 3, 100, 0, false}};
        QVERIFY(lines == expected);
    }
}

void TestJustify::linesAboveAnEditStay()
{
    QRandomGenerator random(2);
    for (int round = 0; round < 200; ++round) {
        std::vector<Piece> pieces = randomPieces(random, 60);
        const std::vector<Line> before = breakLines(pieces, 200, spaceWidth, Mode::Lines);
        QVERIFY(before.size() > 4);
        // Another text from the middle of a line on.
        const size_t edited = 2 + size_t(random.bounded(int(before.size()) - 3));
        pieces.resize(size_t(before[edited].first) + 2);
        for (const Piece &piece : randomPieces(random, 30))
            pieces.push_back(piece);
        const std::vector<Line> after = breakLines(pieces, 200, spaceWidth, Mode::Lines);
        // (The line before the edited one looks at the first word of that.)
        for (size_t i = 0; i + 1 < edited; ++i)
            QVERIFY(after.at(i) == before.at(i));
    }
}

void TestJustify::linesDivideNoThirdInARow()
{
    // Not where the line can be filled another way.
    QRandomGenerator random(6);
    const auto hyphen = [](const Piece &piece) { return piece.dash || piece.after == Piece::After::Hyphen; };
    int kept = 0;
    for (int round = 0; round < 300; ++round) {
        const std::vector<Piece> pieces = randomPieces(random, 60, true);
        int run = 0;
        for (const Line &line : breakLines(pieces, 200, spaceWidth, Mode::Lines)) {
            const bool divided = hyphen(pieces[size_t(line.end - 1)]);
            if (run >= 2 && divided) {
                for (int end = line.first + 1; end < line.end + 6 && end < int(pieces.size()); ++end) {
                    const justify::Score other = justify::score(pieces, {{line.first, end}}, 200, spaceWidth, Mode::Lines);
                    QVERIFY(hyphen(pieces[size_t(end - 1)]) || other.overfull || other.unfilled);
                }
            }
            kept += run >= 2 && !divided;
            run = divided ? run + 1 : 0;
        }
    }
    QVERIFY(kept > 10);
}

void TestJustify::theParagraphIsTheBestThereIs()
{
    // Against every way to break short texts: so also no third hyphen in a
    // row where there is another way.
    QRandomGenerator random(3);
    for (int round = 0; round < 150; ++round) {
        const std::vector<Piece> pieces = randomPieces(random, 6, true);
        const int n = int(pieces.size());
        const qreal width = 60 + random.bounded(60);
        std::optional<justify::Score> best;
        for (int breaks = 0; breaks < 1 << qMin(n - 1, 14); ++breaks) {
            std::vector<Line> lines;
            int first = 0;
            for (int i = 1; i <= n; ++i) {
                if (i == n || breaks & (1 << (i - 1))) {
                    lines.push_back({first, i});
                    first = i;
                }
            }
            const justify::Score score = justify::score(pieces, lines, width, spaceWidth, Mode::Paragraph);
            if (!best || score < *best)
                best = score;
        }
        if (n - 1 > 14)
            continue;
        const justify::Score made = justify::score(pieces, breakLines(pieces, width, spaceWidth, Mode::Paragraph),
                                                   width, spaceWidth, Mode::Paragraph);
        QCOMPARE(made.overfull, best->overfull);
        QCOMPARE(made.unfilled, best->unfilled);
        QCOMPARE(made.hyphenRuns, best->hyphenRuns);
        QVERIFY(qAbs(made.demerits - best->demerits) <= 1e-6 * best->demerits);
    }
}

void TestJustify::theParagraphIsNoWorseThanTheLines()
{
    QRandomGenerator random(4);
    int better = 0;
    for (int round = 0; round < 200; ++round) {
        const std::vector<Piece> pieces = randomPieces(random, 80);
        const qreal width = 150 + random.bounded(300);
        const auto scoreOf = [&](Mode mode) {
            return justify::score(pieces, breakLines(pieces, width, spaceWidth, mode), width, spaceWidth, mode);
        };
        const justify::Score whole = scoreOf(Mode::Paragraph);
        justify::Score lines = scoreOf(Mode::Lines);
        better += whole.demerits < lines.demerits - 1;
        lines.demerits += 1e-3; // (Sums in another order.)
        QVERIFY(whole <= lines);
    }
    QVERIFY(better > 50);
}

void TestJustify::longParagraphsTakeTimeInProportion()
{
    QRandomGenerator random(5);
    const std::vector<Piece> shorter = randomPieces(random, 4000);
    const std::vector<Piece> longer = randomPieces(random, 32000);
    const auto time = [](const std::vector<Piece> &pieces) {
        double least = 1e9;
        for (int i = 0; i < 5; ++i) {
            const double start = threadCpuMs();
            breakLines(pieces, 400, spaceWidth, Mode::Paragraph);
            least = qMin(least, threadCpuMs() - start);
        }
        return least;
    };
    const double a = time(shorter), b = time(longer);
    qInfo("4000 words: %.2f ms, 32000: %.2f ms", a, b);
    // 8 times the text; 64 times the time if it were quadratic.
    QVERIFY(b < 24 * qMax(a, threadCpuStepMs));
}

void TestJustify::layingOutTakesTimeInProportion()
{
    // Of blocks as the view makes them: paragraphs, and long ones. (Printed
    // to compare: optimized, justified takes about twice the plain time.)
    const auto time = [](const QString &markdown, Mode mode, int blocks) {
        const RenderContext ctx = context(mode, 400);
        const QByteArray utf8 = markdown.toUtf8();
        const rust::Vec<core::Block> parsed = core::blocks(rust::Str(utf8.constData(), utf8.size()),
                                                           core::RenderOptions{false, true, true, true, 1});
        double least = 1e9;
        for (int i = 0; i < 7; ++i) {
            const double start = threadCpuMs();
            for (int b = 0; b < blocks; ++b)
                RenderedBlock::create(parsed.at(0), markdown, ctx);
            least = qMin(least, threadCpuMs() - start);
        }
        return least / blocks;
    };
    const QString more = QString::fromLatin1(prose) + u' ';
    double shorter = 0;
    for (const auto &[name, text, blocks] : {std::tuple{"paragraph", QString::fromLatin1(prose), 20},
                                             std::tuple{"marked", QString::fromLatin1(marked), 20},
                                             std::tuple{"2,500 characters", more.repeated(7), 4},
                                             std::tuple{"20,000 characters", more.repeated(56), 1},
                                             // (An arrow of another font, an "e" of two characters.)
                                             std::tuple{"2,500, mixed", (more + QString::fromUtf8("a \u2192 b cafe\u0301 ")).repeated(7), 4},
                                             std::tuple{"20,000, mixed", (more + QString::fromUtf8("a \u2192 b cafe\u0301 ")).repeated(56), 1}}) {
        const double plain = time(text, Mode::Off, blocks);
        const double lines = time(text, Mode::Lines, blocks);
        const double paragraph = time(text, Mode::Paragraph, blocks);
        qInfo("%s: %.2f ms, lines %.2f ms (%.1f), paragraph %.2f ms (%.1f)", name, plain, lines, lines / plain,
              paragraph, paragraph / plain);
        if (blocks == 4)
            shorter = paragraph;
        else if (blocks == 1) // 8 times the text.
            QVERIFY2(paragraph < 24 * qMax(shorter, threadCpuStepMs), qPrintable(QStringLiteral("%1 and %2 ms").arg(shorter).arg(paragraph)));
    }
}

void TestJustify::linesReachTheEdge_data()
{
    QTest::addColumn<Mode>("mode");
    QTest::addColumn<int>("width");
    for (const int width : {220, 300, 380, 640}) {
        QTest::addRow("lines %d", width) << Mode::Lines << width;
        QTest::addRow("paragraph %d", width) << Mode::Paragraph << width;
    }
}

void TestJustify::linesReachTheEdge()
{
    QFETCH(Mode, mode);
    QFETCH(int, width);
    QTextDocument doc;
    doc.setDocumentMargin(0);
    doc.setDefaultFont(theme::textFont());
    doc.setPlainText(QString::fromLatin1(prose));
    JustifiedText justified;
    justified.layOut(doc, width, mode, QStringLiteral("Inconsolata"));
    QCOMPARE(justified.textOf(doc.toPlainText()), QString::fromLatin1(prose));
    const QTextLayout *layout = doc.begin().layout();
    int hyphens = 0;
    int unfilled = 0;
    for (int i = 0; i < layout->lineCount(); ++i) {
        const QTextLine line = layout->lineAt(i);
        const QString text = doc.begin().text().mid(line.textStart(), line.textLength());
        const bool last = i + 1 == layout->lineCount();
        QCOMPARE(text.endsWith(QChar(QChar::LineSeparator)), !last);
        const qreal end = line.cursorToX(line.textStart() + line.textLength() - (last ? 0 : 1));
        hyphens += text.contains(QStringLiteral("-\u2028"));
        QVERIFY2(end < width + (mode == Mode::Paragraph && !last ? 5 : 0.5), qPrintable(QString::number(end)));
        unfilled += !last && end < width - 0.5;
    }
    // (Three words of a very narrow line cannot always fill it.)
    QVERIFY2(unfilled <= (width > 220 ? 0 : mode == Mode::Lines ? 3 : 1), qPrintable(QString::number(unfilled)));
    if (width < 640)
        QVERIFY(hyphens > 0);
    justified.undo(doc);
    QCOMPARE(doc.toPlainText(), QString::fromLatin1(prose));
    QVERIFY(doc.begin().layout()->formats().isEmpty());
}

void TestJustify::breaksAreInvisible_data()
{
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<Mode>("mode");
    for (const Mode mode : {Mode::Lines, Mode::Paragraph}) {
        const char *name = mode == Mode::Lines ? "lines" : "paragraph";
        QTest::addRow("prose, %s", name) << QString::fromLatin1(prose) << mode;
        QTest::addRow("marked, %s", name) << QString::fromLatin1(marked) << mode;
        QTest::addRow("quote, %s", name) << QStringLiteral("> ") + QString::fromLatin1(marked) << mode;
        QTest::addRow("list, %s", name) << QStringLiteral("- %1\n- [ ] %2\n").arg(QLatin1String(prose), QLatin1String(marked)) << mode;
        QTest::addRow("own breaks, %s", name)
            << QString::fromLatin1(prose).replace(QStringLiteral("rivers, "), QStringLiteral("rivers,<br>"))
                   .replace(QStringLiteral("Typographical"), QStringLiteral("Typo\u00adgraphical")) << mode;
    }
}

void TestJustify::breaksAreInvisible()
{
    QFETCH(QString, markdown);
    QFETCH(Mode, mode);
    const auto plain = render(markdown, context(Mode::Off, 230));
    const auto block = render(markdown, context(mode, 230));
    const QString text = plain->renderedText();
    QCOMPARE(block->renderedText(), text);

    // The lines follow each other, and somewhere a word is divided.
    const auto lines = linesOf(*block);
    QVERIFY(lines.size() > 5);
    int divided = 0;
    for (int i = 0; i < lines.size(); ++i) {
        QVERIFY(lines[i].first == (i == 0 ? 0 : lines[i - 1].second)
                || (text.at(lines[i - 1].second) == u'\n' && lines[i].first == lines[i - 1].second + 1));
        divided += i > 0 && text.at(lines[i].first - 1).isLetter() && text.at(lines[i].first).isLetter();
    }
    QVERIFY(divided > 0);
    QCOMPARE(lines.last().second, int(text.size()));

    qreal lastTop = -1;
    for (int at = 0; at <= text.size(); ++at) {
        const std::optional<QRectF> caret = block->caretRect(at);
        QVERIFY(caret);
        QVERIFY(caret->top() >= lastTop);
        lastTop = caret->top();
        // A click where the caret is gives the position back.
        // (Or one drawn at the same place: a soft hyphen has no width.)
        QCOMPARE(block->caretRect(block->hitTest(caret->center())), caret);
        QCOMPARE(block->caretRect(block->hitTestInLine(caret->center())), caret);
        // On the line lineAt() says.
        const auto [start, end] = block->lineAt(at);
        QCOMPARE(block->caretRect(start)->top(), caret->top());
        // Past the line's end: its end, or (InLine) a place still on it.
        const QPointF past(300, caret->center().y());
        QVERIFY(block->hitTest(past) == end || block->hitTest(past) == end - 1);
        QCOMPARE(block->caretRect(block->hitTestInLine(past))->top(), caret->top());
    }
}

void TestJustify::whatIsNotJustified_data()
{
    QTest::addColumn<QString>("markdown");
    const QString text = QString::fromLatin1(prose);
    QTest::newRow("heading") << QStringLiteral("## ") + text;
    QTest::newRow("table") << QStringLiteral("| a | b |\n|---|---|\n| %1 | %1 |\n").arg(text);
    QTest::newRow("code") << QStringLiteral("```\n%1\n```\n").arg(text);
    QTest::newRow("centred") << QStringLiteral("<p align=\"center\">%1</p>\n").arg(text);
    QTest::newRow("one line") << QStringLiteral("A line.");
    QTest::newRow("right to left") << QStringLiteral("\u05d0\u05d1\u05d2 ").repeated(60);
}

void TestJustify::whatIsNotJustified()
{
    QFETCH(QString, markdown);
    const auto plain = render(markdown, context(Mode::Off, 300));
    for (const Mode mode : {Mode::Lines, Mode::Paragraph}) {
        const auto block = render(markdown, context(mode, 300));
        QCOMPARE(block->height(), plain->height());
        QCOMPARE(painted(*block, 300), painted(*plain, 300));
    }
}

void TestJustify::selectionStopsAtTheHyphen()
{
    const auto block = render(QString::fromLatin1(prose), context(Mode::Lines, 300));
    const Divided word = dividedWord(*block);
    QVERIFY(word.at > 0);
    const QColor selection = theme::color(theme::Role::selection);
    RenderedSelection selected;
    selected.ranges = {{word.from, word.at}};
    const QRectF start = *block->caretRect(word.from);
    const QRectF next = *block->caretRect(word.at);
    QVERIFY(next.top() > start.top());
    const QRect line(0, int(start.top()) + 2, 340, int(start.height()) - 4);
    const QRect below(0, int(next.top()) + 2, 340, int(next.height()) - 4);
    // The part before the break: marked up to the hyphen, nothing on the next line.
    const QImage before = painted(*block, 300, selected);
    QVERIFY(colored(before, line, selection) > 200);
    QCOMPARE(colored(before, below, selection), 0);
    int right = 0;
    for (int x = 0; x < before.width(); ++x) {
        if (colored(before, QRect(x, line.top(), 1, line.height()), selection) > 0)
            right = x;
    }
    // The part after it: only on the next line.
    selected.ranges = {{word.at, word.to}};
    const QImage after = painted(*block, 300, selected);
    QCOMPARE(colored(after, line, selection), 0);
    QVERIFY(colored(after, below, selection) > 100);
    // The whole word: both, and the hyphen between them.
    selected.ranges = {{word.from, word.to}};
    const QImage whole = painted(*block, 300, selected);
    QVERIFY(colored(whole, below, selection) > 100);
    QVERIFY(colored(whole, QRect(right + 1, line.top(), 340 - right, line.height()), selection) > 0);
}

void TestJustify::linksGoOnOverABreak()
{
    const QString markdown = QStringLiteral("Text with a [considerably incomprehensible characteristic interruption of typographical "
                                            "considerations](https://example.com/a) in it.");
    for (const Mode mode : {Mode::Lines, Mode::Paragraph}) {
        const auto block = render(markdown, context(mode, 200));
        const QString text = block->renderedText();
        const Divided word = dividedWord(*block);
        QVERIFY(word.at > 0);
        const int from = int(text.indexOf(QStringLiteral("considerably")));
        const int to = int(text.indexOf(QStringLiteral(" in it")));
        for (int at = 0; at < text.size(); ++at) {
            if (text.at(at).isSpace())
                continue;
            const QRectF caret = *block->caretRect(at);
            const QString address = block->anchorAt(QPointF(caret.left() + 2, caret.center().y()));
            QCOMPARE(address, at >= from && at < to ? QStringLiteral("https://example.com/a") : QString());
        }
        // On the hyphen too.
        const QRectF last = *block->caretRect(word.at - 1);
        QCOMPARE(block->anchorAt(QPointF(197, last.center().y())), QStringLiteral("https://example.com/a"));
    }
}

void TestJustify::reflowIsAFreshRender()
{
    const QString markdown = QStringLiteral("- %1\n- [ ] %2\n").arg(QLatin1String(prose), QLatin1String(marked));
    for (const Mode mode : {Mode::Lines, Mode::Paragraph}) {
        const auto block = render(markdown, context(mode, 230));
        RenderContext ctx = context(mode, 900);
        for (const qreal width : {900.0, 260.0, 410.0}) {
            ctx.width = width;
            if (width < 300) {
                ctx.font.setPointSizeF(ctx.font.pointSizeF() * 1.25);
                ctx.codeFont.setPointSizeF(ctx.codeFont.pointSizeF() * 1.25);
            }
            QVERIFY(block->reflow(ctx));
            const auto fresh = render(markdown, ctx);
            QCOMPARE(block->renderedText(), fresh->renderedText());
            QCOMPARE(linesOf(*block), linesOf(*fresh));
            QCOMPARE(block->height(), fresh->height());
            QCOMPARE(painted(*block, width), painted(*fresh, width));
        }
    }
}

void TestJustify::typingInADividedWord()
{
    const QString text = QString::fromLatin1(prose);
    Shown shown(text);
    QCOMPARE(shown.block().justification(), Mode::Lines);
    const Divided word = dividedWord(shown.block());
    QVERIFY(word.at > 0);
    // Before the last letter of the line, at the break and after it.
    for (const int at : {word.at - 1, word.at, word.at + 1}) {
        shown.doc->setPlainText(text);
        shown.model->flush();
        shown.view->grab();
        shown.setCaret(at);
        QTest::keyClicks(shown.view.get(), QStringLiteral("xy"));
        QString expected = text;
        expected.insert(at, QStringLiteral("xy"));
        QCOMPARE(shown.doc->toPlainText(), expected);
        QCOMPARE(shown.caret(), at + 2);
        QCOMPARE(shown.view->renderedTextAt(0), expected);
        QCOMPARE(shown.view->expandedBlockCount(), 0); // (It stays rendered.)
        QTest::keyClick(shown.view.get(), Qt::Key_Backspace);
        QTest::keyClick(shown.view.get(), Qt::Key_Backspace);
        QCOMPARE(shown.doc->toPlainText(), text);
        QCOMPARE(shown.view->renderedTextAt(0), text);
    }
}

void TestJustify::typingKeepsTheLinesAbove()
{
    Shown shown(QString::fromLatin1(prose));
    const auto lines = linesOf(shown.block());
    QVERIFY(lines.size() > 8);
    const int edited = 5;
    shown.setCaret(lines[edited].first + 3);
    for (const char c : QByteArray("some more words typed here")) {
        QTest::keyClick(shown.view.get(), c);
        const auto now = linesOf(shown.block());
        // (The line before the edited one may take its first word.)
        QCOMPARE(now.first(edited - 1), lines.first(edited - 1));
        QCOMPARE(shown.view->renderedTextAt(0), shown.doc->toPlainText());
    }
}

void TestJustify::deletingAroundABreak()
{
    const QString text = QString::fromLatin1(prose);
    Shown shown(text);
    const Divided word = dividedWord(shown.block());
    for (const auto &[key, at] : {std::pair{Qt::Key_Backspace, word.at - 1}, std::pair{Qt::Key_Delete, word.at}}) {
        shown.doc->setPlainText(text);
        shown.model->flush();
        shown.view->grab();
        shown.setCaret(word.at);
        QTest::keyClick(shown.view.get(), key);
        QCOMPARE(shown.doc->toPlainText(), QString(text).remove(at, 1));
        QCOMPARE(shown.view->renderedTextAt(0), shown.doc->toPlainText());
        QCOMPARE(shown.caret(), at);
    }
    // The divided word, selected.
    shown.doc->setPlainText(text);
    shown.model->flush();
    shown.view->grab();
    shown.setCaret(word.to, word.from);
    QTest::keyClicks(shown.view.get(), QStringLiteral("new"));
    QCOMPARE(shown.doc->toPlainText(), text.left(word.from) + QStringLiteral("new") + text.mid(word.to));
    QCOMPARE(shown.view->renderedTextAt(0), shown.doc->toPlainText());
}

void TestJustify::selectingAndCopyingADividedWord()
{
    const QString text = QString::fromLatin1(prose);
    for (const bool locked : {false, true}) {
        Shown shown(text);
        shown.view->setReadOnly(locked);
        shown.view->grab();
        const Divided word = dividedWord(shown.block());
        QVERIFY(word.at > 0);
        // A double click on either part of a word takes all of it.
        for (const int at : {word.from + 1, word.at + 1}) {
            shown.setCaret(word.to, word.from);
            shown.view->copy();
            QCOMPARE(QGuiApplication::clipboard()->text(), text.mid(word.from, word.to - word.from));
            if (!locked) // (There a double click opens the source.)
                continue;
            const QPoint point = shown.view->pointAt(at);
            QTest::mouseDClick(shown.view->viewport(), Qt::LeftButton, {}, point);
            QCOMPARE(shown.view->textCursor().selectedText(), text.mid(word.from, word.to - word.from));
            QTest::mouseRelease(shown.view->viewport(), Qt::LeftButton, {}, point);
            QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 20); // (Not a third click.)
        }
        // Everything: the text of the file.
        shown.view->selectAll();
        shown.view->copy();
        QCOMPARE(QGuiApplication::clipboard()->text(), text);
        QVERIFY(!shown.view->renderedTextAt(0).contains(QChar(QChar::LineSeparator)));
    }
}

void TestJustify::keysGoOverTheBreaks()
{
    const QString text = QString::fromLatin1(prose);
    Shown shown(text);
    VisualView *view = shown.view.get();
    const auto lines = linesOf(shown.block());
    // Right: every place in the text, one after the other; Left: back.
    shown.setCaret(0);
    for (int at = 1; at <= text.size(); ++at) {
        QTest::keyClick(view, Qt::Key_Right);
        QCOMPARE(shown.caret(), at);
    }
    for (int at = int(text.size()) - 1; at >= 0; --at) {
        QTest::keyClick(view, Qt::Key_Left);
        QCOMPARE(shown.caret(), at);
    }
    // Down and Up: every line, whatever it ends in, from anywhere in one.
    const auto lineOf = [&](int position) {
        for (int i = 0; i < lines.size(); ++i) {
            if (position < lines[i].second || i + 1 == lines.size())
                return i;
        }
        return -1;
    };
    for (const int from : {0, 6, lines[0].second - 1}) {
        shown.setCaret(from);
        for (int i = 1; i < lines.size(); ++i) {
            QTest::keyClick(view, Qt::Key_Down);
            QCOMPARE(lineOf(shown.caret()), i);
        }
        for (int i = int(lines.size()) - 2; i >= 0; --i) {
            QTest::keyClick(view, Qt::Key_Up);
            QCOMPARE(lineOf(shown.caret()), i);
        }
    }
    // Home and End stay on their line; End twice is End once. Shift+End
    // takes the line's text to its end.
    for (int i = 0; i < lines.size(); ++i) {
        const auto [start, end] = lines[i];
        shown.setCaret(start + 2);
        QTest::keyClick(view, Qt::Key_End);
        QCOMPARE(lineOf(shown.caret()), i);
        QVERIFY(shown.caret() >= end - 1);
        const int once = shown.caret();
        QTest::keyClick(view, Qt::Key_End);
        QCOMPARE(shown.caret(), once);
        QTest::keyClick(view, Qt::Key_Home);
        QCOMPARE(shown.caret(), start);
        QTest::keyClick(view, Qt::Key_End, Qt::ShiftModifier);
        QCOMPARE(view->textCursor().selectedText().trimmed(), text.mid(start, end - start).trimmed());
    }
}

void TestJustify::theSettingIsAppliedAtOnce()
{
    const QString text = QString::fromLatin1(prose);
    Settings::instance().setValue(key::justifyText, QStringLiteral("off"));
    Shown shown(text);
    const auto mode = [&] {
        shown.view->grab();
        return shown.block().justification();
    };
    QCOMPARE(mode(), Mode::Off);
    const qreal height = shown.block().height();
    Settings::instance().setValue(key::justifyText, QStringLiteral("everywhere"));
    QCOMPARE(mode(), Mode::Lines);
    QVERIFY(shown.block().height() <= height);
    Settings::instance().setValue(key::justifyText, QStringLiteral("columns")); // (This view scrolls.)
    QCOMPARE(mode(), Mode::Off);
}

void TestJustify::theLockWeighsTheWholeParagraph()
{
    const QString text = QString::fromLatin1(prose) + u' ' + QString::fromLatin1(marked);
    Shown shown(text);
    const auto mode = [&] {
        shown.view->grab();
        return shown.block().justification();
    };
    QCOMPARE(mode(), Mode::Lines);
    // With the caret in it or not, all the same.
    shown.setCaret(40);
    QCOMPARE(mode(), Mode::Lines);
    shown.view->clearFocus();
    QCOMPARE(mode(), Mode::Lines);
    shown.view->setReadOnly(true);
    QCOMPARE(mode(), Mode::Paragraph);
    shown.view->setReadOnly(false);
    QCOMPARE(mode(), Mode::Lines);
}

void TestJustify::onlyColumnsAreJustified()
{
    // The default: View Only in columns, and nowhere else.
    Settings::instance().setValue(key::justifyText, QStringLiteral("columns"));
    const QString text = QString::fromLatin1(prose) + u' ' + QString::fromLatin1(marked);
    Shown shown(text, 1000);
    shown.view->setReadOnly(true);
    shown.view->grab();
    QCOMPARE(shown.block().justification(), Mode::Off);
    shown.view->setReadMode(true);
    shown.view->setReadColumns(2);
    shown.view->grab();
    QCOMPARE(shown.block().justification(), Mode::Paragraph);
    shown.view->setReadMode(false);
    shown.view->grab();
    QCOMPARE(shown.block().justification(), Mode::Off);

    // Beside the source the preview scrolls.
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("text.md")));
    QVERIFY(file.open(QIODevice::WriteOnly) && file.write(text.toUtf8()) > 0);
    file.close();
    DocumentTab tab;
    QVERIFY(tab.load(file.fileName()));
    tab.resize(1200, 700);
    tab.show();
    tab.setViewMode(DocumentTab::ViewMode::SourceVisual);
    VisualView *preview = tab.visualView();
    QVERIFY(preview);
    preview->grab();
    QTRY_VERIFY(preview->renderedBlockOfLine(0));
    QCOMPARE(preview->renderedBlockOfLine(0)->justification(), Mode::Off);
    Settings::instance().setValue(key::justifyText, QStringLiteral("everywhere"));
    preview->grab();
    QCOMPARE(preview->renderedBlockOfLine(0)->justification(), Mode::Paragraph);
}

void TestJustify::editingInColumns()
{
    // The Visual Editor in columns, justified as Preferences have it without a
    // word: a paragraph that goes on in the second column.
    Settings::instance().setValue(key::justifyText, QStringLiteral("columns"));
    // (Long words, so that many lines divide one.)
    const QString words = QStringLiteral(
        "Typographical considerations notwithstanding, automatic justification considerably improves "
        "readability. Imperceptible modifications distribute irregularities throughout neighbouring "
        "paragraphs, particularly when characteristic interruptions accompany extraordinarily "
        "complicated documentation or international correspondence. ");
    const QString paragraph = words.repeated(4).trimmed();
    const QString text = paragraph + QStringLiteral("\n\n") + words.trimmed();
    Shown shown(text);
    ProbeView *view = shown.view.get();
    view->resize(800, 420);
    view->setReadChars(40);
    view->setReadColumns(2);
    view->setReadMode(true);
    view->grab();
    QCOMPARE(view->readColumnCount(), 2);
    QCOMPARE(shown.block().justification(), Mode::Lines);

    // The caret is drawn where a click puts it, everywhere on the screen.
    int second = -1; // The first character in the second column.
    int first = -1, last = -1;
    const int middle = view->viewport()->width() / 2;
    for (int at = 0; at < text.size(); ++at) {
        const QRectF caret = view->caretRect(at);
        if (caret.isNull())
            continue;
        first = first < 0 ? at : first;
        last = at;
        if (second < 0 && caret.left() > middle)
            second = at;
        if (at % 7 != 0 || shown.doc->findBlock(at).length() < 2)
            continue;
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, caret.center().toPoint() + QPoint(1, 0));
        const QRectF clicked = view->caretRect(shown.caret());
        QVERIFY2(qAbs(clicked.top() - caret.top()) < 1 && qAbs(clicked.left() - caret.left()) < 12,
                 qPrintable(QStringLiteral("%1: %2").arg(at).arg(shown.caret())));
        QTest::qWait(1);
    }
    QCOMPARE(first, 0);
    QVERIFY(second > 0 && last > second);
    const QTextBlock split = shown.doc->findBlock(second);
    QVERIFY(split.position() < second); // (It is in both columns.)

    // Typing in the divided words of that paragraph, in either column: the
    // text gets what is typed, the screen stays, and so do the lines above.
    const int line = split.blockNumber();
    const auto lines = linesOf(shown.block(line));
    const auto range = view->readLineRange();
    int tried = 0;
    for (int i = 1; i + 1 < lines.size(); ++i) {
        const int at = split.position() + lines[i].second;
        if (!text.at(at - 1).isLetter() || !text.at(at).isLetter() || view->caretRect(at).isNull())
            continue;
        ++tried;
        const QRectF above = view->caretRect(split.position() + lines[i - 1].first);
        shown.setCaret(at);
        QTest::keyClicks(view, QStringLiteral("xy"));
        QCOMPARE(shown.doc->toPlainText(), QString(text).insert(at, QStringLiteral("xy")));
        QCOMPARE(view->renderedTextAt(line), QString(paragraph).insert(at - split.position(), QStringLiteral("xy")));
        QCOMPARE(view->expandedBlockCount(), 0);
        const auto now = linesOf(shown.block(line));
        QCOMPARE(now.first(i), lines.first(i));
        QCOMPARE(view->caretRect(split.position() + lines[i - 1].first), above);
        QVERIFY(!view->caretRect(shown.caret()).isNull());
        QCOMPARE(view->readLineRange().first, range.first);
        QTest::keyClick(view, Qt::Key_Backspace);
        QTest::keyClick(view, Qt::Key_Backspace);
        QCOMPARE(shown.doc->toPlainText(), text);
        QCOMPARE(linesOf(shown.block(line)), lines);
    }
    QVERIFY(tried > 0);

    // Down goes line by line, from the first column into the second.
    shown.setCaret(split.position() + 4);
    QRectF before = view->caretRect(shown.caret());
    bool crossed = false;
    for (int i = 1; i < lines.size(); ++i) {
        QTest::keyClick(view, Qt::Key_Down);
        const auto [start, end] = lines[i];
        const int at = shown.caret() - split.position();
        QVERIFY2(at >= start && at < qMax(end, start + 1), qPrintable(QStringLiteral("%1: %2").arg(i).arg(at)));
        const QRectF caret = view->caretRect(shown.caret());
        crossed |= caret.left() > middle && before.left() < middle;
        before = caret;
    }
    QVERIFY(crossed);

    // Locked, the same columns weigh whole paragraphs.
    view->setReadOnly(true);
    view->grab();
    QCOMPARE(shown.block().justification(), Mode::Paragraph);
}

void TestJustify::screenshots()
{
    if (qEnvironmentVariableIsEmpty("VN_SCREENSHOT_DIR"))
        QSKIP("VN_SCREENSHOT_DIR is not set");
    const QDir dir(qEnvironmentVariable("VN_SCREENSHOT_DIR"));
    const QString text = QStringLiteral(
        "## Setting text in narrow columns\n\n"
        "Automatic justification sets every line of a paragraph to the same length. With short lines the spaces "
        "between words grow until they form white rivers, unless the program may also **divide long words**, "
        "considers the paragraph as a whole, and changes the width of the letters imperceptibly.\n\n"
        "The best known method is [described by Donald Knuth and Michael Plass](https://example.com/plass), who gave "
        "each paragraph a cost and chose the breakpoints with the least. The setting `justify_text` turns it on; the "
        "badness of a line is about $100\\,r^3$, where $r$ says how far its spaces are stretched.\n\n"
        "What a careful compositor does:\n\n"
        "- keeps the spaces between words approximately as wide as each other, and never doubles them;\n"
        "- divides words only where the pronunciation allows it, and not at the end of three consecutive lines;\n"
        "- [ ] lets hyphens and full stops stand *slightly* past the margin, which makes it look straighter.\n\n"
        "> Typographical considerations notwithstanding, readability improves considerably when neither the "
        "letterspacing nor the interword spacing attracts attention.\n\n"
        "Experienced readers recognise words by their overall appearance rather than letter by letter. "
        "Irregularities interrupt that recognition, so the characteristic requirement of comfortable typesetting is "
        "uniformity: comparable distances, comparable darkness, and predictable positions for the beginning of "
        "every line. The documentation is at <https://example.com/documentation/typography/justification.html>.\n");
    struct Shot
    {
        const char *name;
        const char *setting;
        bool locked;
    };
    for (const auto &[columns, chars, width] : {std::tuple{2, 50, 980}, std::tuple{3, 40, 1160}}) {
        for (const Shot &shot : {Shot{"off", "off", true}, Shot{"lines", "columns", false}, Shot{"paragraph", "columns", true}}) {
            Settings::instance().setValue(key::justifyText, QString::fromLatin1(shot.setting));
            Shown shown(text, width);
            shown.view->resize(width, columns == 2 ? 640 : 560);
            shown.view->setReadOnly(shot.locked);
            shown.view->setReadChars(chars);
            shown.view->setReadColumns(columns);
            shown.view->setReadMode(true);
            shown.view->grab();
            QVERIFY(shown.view->waitForMath());
            QTest::qWait(100);
            QCOMPARE(shown.view->readColumnCount(), columns);
            QVERIFY(shown.view->grab().save(dir.filePath(
                QStringLiteral("%1-columns-%2.png").arg(columns).arg(QLatin1String(shot.name)))));
        }
    }
}

QTEST_MAIN(TestJustify)
#include "test_justify.moc"
