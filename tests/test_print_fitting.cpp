// Printing a Markdown file with its pages fitted like LaTeX (Options::
// fitPages): the space between blocks gives up a little so that the next
// block stays on the page, and spreads so that a page that ends because the
// next block does not fit ends at its foot; never overlapping, clipping or
// moving anything else. Off, the pages are as they were. Set
// VN_SCREENSHOT_DIR to also save the pages, fitted and not.
#include "Settings.h"
#include "Theme.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QFrame>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QPdfWriter>
#include <QScrollArea>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <algorithm>

using namespace vn;
using namespace vn::print;

namespace {

PageSetup letter()
{
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::Letter);
    return setup;
}

const QSizeF content = letter().contentRect().size(); // 468 x 648

MarkdownSource::Options options(bool fit, int columns = 1)
{
    MarkdownSource::Options o;
    o.columns = columns;
    o.paper = letter().paperSize();
    o.margins = letter().margin();
    o.fitPages = fit;
    return o;
}

// The layout's unit is about a 96th of an inch (fitted to the body text's
// pixels): where a column ends is known to within one, at most a point.
constexpr qreal unit = 1;

// A paragraph of `lines` lines (hard line breaks), which cannot be cut
// (two lines each side) if it has fewer than 4.
QString lines(int n, int count)
{
    QStringList list;
    for (int i = 0; i < count; ++i)
        list.append(QStringLiteral("Paragraph %1, line %2.").arg(n).arg(i + 1));
    return list.join(QStringLiteral("\\\n")) + QStringLiteral("\n\n");
}

// The blocks of a page's column in the text (not footnotes, nor pictures at
// the foot, nor text beside a figure), top down.
QList<MarkdownSource::Placed> textOf(const MarkdownSource &source, int page, int column = 0)
{
    QList<MarkdownSource::Placed> result;
    for (const MarkdownSource::Placed &p : source.pageContents(page)) {
        if (p.column == column && !p.footnote && !p.bottom && !p.beside)
            result.append(p);
    }
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) { return a.top < b.top; });
    return result;
}

// The space between each block of a column and the next, in points.
QList<qreal> gapsOf(const QList<MarkdownSource::Placed> &blocks)
{
    QList<qreal> gaps;
    for (qsizetype i = 1; i < blocks.size(); ++i)
        gaps.append(blocks[i].top - (blocks[i - 1].top + blocks[i - 1].height));
    return gaps;
}

// Nothing overlaps, nothing passes the column's foot (nor the footnotes and
// pictures at it): an empty string, else what is wrong.
QString laidOutWell(const MarkdownSource &source)
{
    QStringList wrong;
    const int columns = source.options().columns;
    for (int page = 0; page < source.pageCount(); ++page) {
        if (source.isSideways(page))
            continue;
        for (int c = 0; c < columns; ++c) {
            const QList<MarkdownSource::Placed> blocks = textOf(source, page, c);
            qreal foot = content.height();
            for (const MarkdownSource::Placed &p : source.pageContents(page)) {
                if (p.column == c && (p.footnote || p.bottom))
                    foot = qMin(foot, p.top);
            }
            for (qsizetype i = 0; i < blocks.size(); ++i) {
                const qreal bottom = blocks[i].top + blocks[i].height;
                if (i + 1 < blocks.size() && bottom > blocks[i + 1].top + 0.01)
                    wrong.append(QStringLiteral("page %1: lines %2 and %3 overlap").arg(page + 1).arg(blocks[i].firstLine)
                                     .arg(blocks[i + 1].firstLine));
                if (bottom > foot + 0.01)
                    wrong.append(QStringLiteral("page %1: line %2 passes the foot (%3 > %4)").arg(page + 1)
                                     .arg(blocks[i].firstLine).arg(bottom).arg(foot));
            }
        }
    }
    return wrong.join(QStringLiteral("; "));
}

// The source lines each page starts with, and its blocks' tops.
QList<QList<std::pair<int, qreal>>> layoutOf(const MarkdownSource &source)
{
    QList<QList<std::pair<int, qreal>>> pages;
    for (int page = 0; page < source.pageCount(); ++page) {
        QList<std::pair<int, qreal>> blocks;
        for (const MarkdownSource::Placed &p : source.pageContents(page))
            blocks.append({p.firstLine, p.top});
        pages.append(blocks);
    }
    return pages;
}

void savePage(const MarkdownSource &source, int page, const QString &name)
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty() || page < 0 || page >= source.pageCount())
        return;
    QDir().mkpath(dir);
    DocumentInfo info;
    info.name = name + QStringLiteral(".md");
    renderPage(letter(), info, source, page, 850).save(QDir(dir).filePath(QStringLiteral("%1-p%2.png").arg(name).arg(page + 1)));
}

// The pages as a PDF, as Save as PDF writes them.
void savePdf(const MarkdownSource &source, const QString &name)
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        return;
    QDir().mkpath(dir);
    QPdfWriter writer(QDir(dir).filePath(name + QStringLiteral(".pdf")));
    writer.setPageSize(QPageSize(QPageSize::Letter));
    writer.setPageOrientation(QPageLayout::Portrait);
    writer.setResolution(300);
    QList<int> pages;
    for (int page = 0; page < source.pageCount(); ++page)
        pages.append(page);
    DocumentInfo info;
    info.name = name + QStringLiteral(".md");
    QVERIFY(printPages(writer, letter(), info, source, pages));
}

void makePicture(const QString &dir, const QString &name, int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor(0x2f, 0x6f, 0xb8));
    QPainter painter(&image);
    painter.setPen(QPen(Qt::black, 4));
    painter.drawRect(image.rect().adjusted(2, 2, -3, -3));
    painter.end();
    QVERIFY(image.save(QDir(dir).filePath(name)));
}

} // namespace

class TestPrintFitting : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void shrinkKeepsTheLastParagraph();
    void stretchEndsPagesAtTheFoot();
    void offIsAsBefore();
    void headingsKeepTheirPlace();
    void twoColumnsEachFitted();
    void figuresAndMentionsStayRight();
    void footnotesStayAtTheFoot();
    void windowSwitch();

private:
    QTemporaryDir m_dir;
};

void TestPrintFitting::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
    makePicture(m_dir.path(), QStringLiteral("wide.png"), 1600, 800);
}

// One-line paragraphs: the first count that needs a second page fits on
// one when the gaps between them give up a little (a third at most each).
void TestPrintFitting::shrinkKeepsTheLastParagraph()
{
    QString text;
    int count = 0;
    for (int n = 1; n <= 120 && !count; ++n) {
        text += lines(n, 1);
        MarkdownSource off(text, options(false));
        off.paginate(content);
        if (off.pageCount() == 2)
            count = n;
    }
    QVERIFY(count > 10);
    MarkdownSource off(text, options(false));
    off.paginate(content);
    MarkdownSource on(text, options(true));
    on.paginate(content);
    QCOMPARE(off.pageCount(), 2);
    QCOMPARE(on.pageCount(), 1); // One page fewer.
    const QString well = laidOutWell(on);
    QVERIFY2(well.isEmpty(), qPrintable(well));
    // All of them, in order, the last at most at the foot.
    const QList<MarkdownSource::Placed> blocks = textOf(on, 0);
    QCOMPARE(blocks.size(), count);
    QCOMPARE(blocks.constLast().firstLine, blocks.constFirst().firstLine + 2 * (count - 1));
    QVERIFY(blocks.constLast().top + blocks.constLast().height <= content.height() + 0.01);
    // Each gap tightened by at most a third of it.
    const QList<qreal> natural = gapsOf(textOf(off, 0));
    const qreal gap = natural.constFirst();
    bool tightened = false;
    for (const qreal g : gapsOf(blocks)) {
        QVERIFY2(g >= gap * 2 / 3 - 0.01, qPrintable(QStringLiteral("%1 of %2").arg(g).arg(gap)));
        QVERIFY(g <= gap + 0.01);
        tightened = tightened || g < gap - 0.01;
    }
    QVERIFY(tightened);
    savePage(off, 0, QStringLiteral("shrink-off"));
    savePage(off, 1, QStringLiteral("shrink-off"));
    savePage(on, 0, QStringLiteral("shrink-on"));
    savePdf(off, QStringLiteral("shrink-off"));
    savePdf(on, QStringLiteral("shrink-on"));
}

// Paragraphs of 3 lines (which cannot be cut): a page ends with room left.
// Fitted, that room is spread over its gaps when they can take it (a third
// of each at most), so its last line ends at the foot; when they cannot,
// the page stays as it is. Not the last page.
void TestPrintFitting::stretchEndsPagesAtTheFoot()
{
    int stretched = 0;
    int short_ = 0;
    // Enough lead-ins that some first page has room its gaps can take,
    // whatever the line height: with 8, body text at 12.25, 13.85, 14.45,
    // 15.05, 16.5 or 18 pt had none. (At 9 pt and less the gaps make room
    // for one more paragraph instead on every first page.)
    for (int lead = 0; lead < 16; ++lead) {
        QString text;
        for (int n = 0; n < lead; ++n)
            text += lines(100 + n, 1);
        for (int n = 0; n < 40; ++n)
            text += lines(n, 3);
        MarkdownSource off(text, options(false));
        off.paginate(content);
        MarkdownSource on(text, options(true));
        on.paginate(content);
        const QString well = laidOutWell(on);
        QVERIFY2(well.isEmpty(), qPrintable(well));
        const QList<MarkdownSource::Placed> before = textOf(off, 0);
        const QList<MarkdownSource::Placed> after = textOf(on, 0);
        if (after.size() != before.size())
            continue; // (The gaps gave up room for one more: a shrink.)
        const QList<qreal> natural = gapsOf(before);
        const qreal gap = natural.constFirst();
        // What the gaps can take: a third of each (down to whole units).
        const qreal most = natural.size() * gap / 3;
        const qreal leastMost = natural.size() * (gap / 3 - unit);
        const qreal left = content.height() - (before.constLast().top + before.constLast().height);
        QVERIFY(left >= 0);
        if (left < 0.01)
            continue; // Full as it is: nothing to spread.
        const QList<qreal> gaps = gapsOf(after);
        if (left <= leastMost) {
            ++stretched;
            QVERIFY2(qAbs(after.constLast().top + after.constLast().height - content.height()) < unit,
                     qPrintable(QString::number(after.constLast().top + after.constLast().height)));
            for (const qreal g : gaps)
                QVERIFY(g >= gap - 0.01 && g <= gap * 4 / 3 + 0.01);
            savePage(off, 0, QStringLiteral("stretch-off-%1").arg(lead));
            savePage(on, 0, QStringLiteral("stretch-on-%1").arg(lead));
            savePdf(off, QStringLiteral("stretch-off-%1").arg(lead));
            savePdf(on, QStringLiteral("stretch-on-%1").arg(lead));
        } else if (left > most + unit) {
            // (The column ends at its last whole unit, up to one short of
            // the foot: a unit's margin, as for leastMost.)
            ++short_;
            QCOMPARE(gaps, natural); // More than they can take: as it is.
        }
        // The last page: never spread, as the text ends there. Its gaps may
        // give up room, as any page's, to keep what would start a page of
        // its own (shrinkKeepsTheLastParagraph): then it held more than its
        // height without that, and ends by its foot.
        const int last = on.pageCount() - 1;
        const QList<MarkdownSource::Placed> end = textOf(on, last);
        qreal givenUp = 0;
        for (const qreal g : gapsOf(end)) {
            QVERIFY2(g <= gap + 0.01, qPrintable(QString::number(g)));
            givenUp += gap - g;
        }
        if (givenUp > 0.01) {
            const qreal bottom = end.constLast().top + end.constLast().height;
            QVERIFY2(bottom + givenUp > content.height() && bottom <= content.height(),
                     qPrintable(QStringLiteral("%1 + %2").arg(bottom).arg(givenUp)));
        }
    }
    QVERIFY(stretched > 0);
    Q_UNUSED(short_);
}

// Off: every gap as high as the Visual view's, on every page; and turning
// it off again gives the same pages as a source that never had it on.
void TestPrintFitting::offIsAsBefore()
{
    QString text;
    for (int n = 0; n < 60; ++n)
        text += n % 7 == 0 ? QStringLiteral("## Part %1\n\n").arg(n) : lines(n, 1 + n % 5);
    MarkdownSource off(text, options(false));
    off.paginate(content);
    qreal gap = -1;
    for (int page = 0; page < off.pageCount(); ++page) {
        for (const qreal g : gapsOf(textOf(off, page))) {
            if (gap < 0)
                gap = g;
            QVERIFY2(qAbs(g - gap) < 0.01, qPrintable(QStringLiteral("page %1: %2, not %3").arg(page + 1).arg(g).arg(gap)));
        }
    }
    MarkdownSource source(text, options(true));
    source.paginate(content);
    QVERIFY(layoutOf(source) != layoutOf(off)); // (Fitted, it differs.)
    source.setOptions(options(false));
    source.paginate(content);
    QCOMPARE(layoutOf(source), layoutOf(off));
    QCOMPARE(source.pageCount(), off.pageCount());
}

// A heading is never left last on a page, fitted or not; the gap before it
// gives up little (LaTeX's section skip shrinks by a seventeenth), and the
// one after it none.
void TestPrintFitting::headingsKeepTheirPlace()
{
    QString text;
    for (int n = 0; n < 80; ++n)
        text += n % 4 == 0 ? QStringLiteral("## Section %1\n\n").arg(n) : lines(n, 2 + n % 3);
    MarkdownSource source(text, options(true));
    source.paginate(content);
    MarkdownSource off(text, options(false));
    off.paginate(content);
    const QString well = laidOutWell(source);
    QVERIFY2(well.isEmpty(), qPrintable(well));
    const qreal natural = gapsOf(textOf(off, 0)).constFirst();
    for (int page = 0; page < source.pageCount(); ++page) {
        const QList<MarkdownSource::Placed> blocks = textOf(source, page);
        QVERIFY(!blocks.isEmpty());
        if (page + 1 < source.pageCount())
            QVERIFY(blocks.constLast().kind != md::RowKind::Heading);
        for (qsizetype i = 1; i < blocks.size(); ++i) {
            const qreal g = blocks[i].top - (blocks[i - 1].top + blocks[i - 1].height);
            if (blocks[i - 1].kind == md::RowKind::Heading)
                QVERIFY2(g >= natural - 0.01, qPrintable(QString::number(g))); // After one: never less
            else if (blocks[i].kind == md::RowKind::Heading)
                QVERIFY2(g >= natural * (1 - 0.2 / 3.5) - 0.01, qPrintable(QString::number(g)));
        }
    }
}

// Two columns: each is fitted on its own, and each but the one the text
// ends in ends at the foot or as it was.
void TestPrintFitting::twoColumnsEachFitted()
{
    QString text;
    for (int n = 0; n < 90; ++n)
        text += lines(n, 1 + n % 3);
    MarkdownSource off(text, options(false, 2));
    off.paginate(content);
    MarkdownSource on(text, options(true, 2));
    on.paginate(content);
    const QString well = laidOutWell(on);
    QVERIFY2(well.isEmpty(), qPrintable(well));
    QVERIFY(on.pageCount() <= off.pageCount());
    int fitted = 0;
    for (int page = 0; page + 1 < on.pageCount(); ++page) {
        for (int c = 0; c < 2; ++c) {
            const QList<MarkdownSource::Placed> blocks = textOf(on, page, c);
            QVERIFY(!blocks.isEmpty());
            if (qAbs(blocks.constLast().top + blocks.constLast().height - content.height()) < unit)
                ++fitted;
        }
    }
    QVERIFY(fitted > 0);
    savePage(off, 0, QStringLiteral("columns-off"));
    savePage(on, 0, QStringLiteral("columns-on"));
}

// A numbered figure that moves on: the paragraph before it still says so,
// and the figure is where the pages say, over nothing.
void TestPrintFitting::figuresAndMentionsStayRight()
{
    QString text = QStringLiteral("# Summit day\n\n");
    for (int n = 0; n < 9; ++n)
        text += lines(n, 2 + n % 3);
    text += QStringLiteral("The last stretch follows the summit ridge to the valley.\n\n"
                           "![View from the summit, looking north.](wide.png)\n\n");
    for (int n = 20; n < 40; ++n)
        text += lines(n, 2);
    for (const bool fit : {false, true}) {
        MarkdownSource::Options o = options(fit);
        o.baseDirectory = m_dir.path();
        o.numberFigures = true;
        o.mentionMoved = true;
        MarkdownSource source(text, o);
        source.paginate(content);
        const QString well = laidOutWell(source);
        QVERIFY2(well.isEmpty(), qPrintable(well));
        const QList<MarkdownSource::Item> items = source.items();
        QCOMPARE(items.size(), 1);
        const QList<std::pair<int, QString>> mentions = source.mentions();
        if (items[0].moved) {
            QCOMPARE(mentions.size(), 1);
            QCOMPARE(mentions.first().second, QStringLiteral(" (Figure 1)"));
        } else {
            QVERIFY(mentions.isEmpty());
        }
        // The figure's place: one of the page's blocks, as high.
        bool found = false;
        for (const MarkdownSource::Placed &p : source.pageContents(items[0].page)) {
            if (p.item == 0) {
                found = true;
                QVERIFY(qAbs(p.top - items[0].rect.top()) < 0.01);
            }
        }
        QVERIFY(found);
        QVERIFY(items[0].rect.bottom() <= content.height() + 0.01);
        savePage(source, items[0].page, QStringLiteral("figure-%1").arg(fit ? QStringLiteral("on") : QStringLiteral("off")));
    }
}

// Footnotes at the foot of the page: the text, stretched or tightened,
// stays above them, and each is placed once.
void TestPrintFitting::footnotesStayAtTheFoot()
{
    QString text = QStringLiteral("A claim.[^a]\n\n");
    for (int n = 0; n < 30; ++n)
        text += n == 12 ? QStringLiteral("Another.[^b]\n\n") : lines(n, 3);
    text += QStringLiteral("[^a]: The first note.\n\n[^b]: The second note, a little longer than the first one.\n");
    MarkdownSource::Options o = options(true);
    o.footnotesAtPageBottom = true;
    MarkdownSource source(text, o);
    source.paginate(content);
    const QString well = laidOutWell(source);
    QVERIFY2(well.isEmpty(), qPrintable(well));
    int notes = 0;
    for (int page = 0; page < source.pageCount(); ++page) {
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (p.footnote) {
                ++notes;
                QVERIFY(p.top + p.height > content.height() - 2); // At the foot.
            }
        }
    }
    QCOMPARE(notes, 2);
    savePage(source, 0, QStringLiteral("footnotes-on"));
}

// The Print window: "Fit pages like LaTeX" under the text size, on by
// default, with an ⓘ that says what it does; it reaches the layout, and is
// kept with the other print settings (a settings file, the last used).
void TestPrintFitting::windowSwitch()
{
    PrintDocument document;
    document.markdown = true;
    document.text = lines(0, 3) + lines(1, 3);
    PrintDialog dialog(document);
    auto *fit = dialog.findChild<QAbstractButton *>(QStringLiteral("fitPages"));
    QVERIFY(fit);
    QVERIFY(fit->isChecked());
    QVERIFY(dialog.settings().fitPages);
    QWidget *sizes = dialog.findChild<QWidget *>(QStringLiteral("sizesSection"));
    QVERIFY(sizes && sizes->isAncestorOf(fit));
    QWidget *row = fit->parentWidget();
    auto *label = row->findChild<QLabel *>();
    QCOMPARE(label->text().remove(u'&'), QStringLiteral("Fit pages like LaTeX"));
    // Right after "Scale the other sizes with it".
    auto *scale = dialog.findChild<QAbstractButton *>(QStringLiteral("scaleSizes"));
    QVERIFY(scale->mapTo(sizes, QPoint()).y() < fit->mapTo(sizes, QPoint()).y());
    auto *info = row->findChild<QToolButton *>(QStringLiteral("PrefInfo"));
    QVERIFY(info);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    info->click();
    QFrame *popup = nullptr;
    QTRY_VERIFY((popup = dialog.findChild<QFrame *>(QStringLiteral("PrefInfoPopup"))));
    QVERIFY(popup->findChild<QLabel *>()->text().contains(QStringLiteral("pages end level")));
    if (const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !dir.isEmpty()) {
        QDir().mkpath(dir);
        popup->grab().save(QDir(dir).filePath(QStringLiteral("dialog-info.png")));
        popup->close();
        dialog.resize(1100, 820);
        // The row in view, as the mock-up shows it.
        auto *scroll = qobject_cast<QScrollArea *>(sizes->parentWidget()->parentWidget()->parentWidget());
        if (scroll)
            scroll->ensureWidgetVisible(fit, 0, 120);
        QTest::qWait(300);
        dialog.grab().save(QDir(dir).filePath(QStringLiteral("dialog.png")));
    }
    popup->close();
    // It reaches the layout.
    QTRY_VERIFY(dialog.source().isComplete());
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog.source());
    QVERIFY(markdown && markdown->options().fitPages);
    fit->click();
    QVERIFY(!dialog.settings().fitPages);
    QTRY_VERIFY(dialog.source().isComplete());
    markdown = dynamic_cast<const MarkdownSource *>(&dialog.source());
    QVERIFY(markdown && !markdown->options().fitPages);
    // Kept: a settings file, and the last used.
    PrintSettings s = dialog.settings();
    QCOMPARE(PrintSettings::fromJson(s.toJson()), std::optional<PrintSettings>(s));
    QVERIFY(!PrintSettings::fromJson(s.toJson())->fitPages);
    s.remember(true);
    QVERIFY(!PrintSettings::lastUsed(true).fitPages);
    s.fitPages = true;
    s.remember(true);
    QVERIFY(PrintSettings::lastUsed(true).fitPages);
    // A file from before it: on.
    QJsonObject old = s.toJson();
    QJsonObject breaks = old.value(QStringLiteral("pageBreaks")).toObject();
    breaks.remove(QStringLiteral("fitPages"));
    old.insert(QStringLiteral("pageBreaks"), breaks);
    QVERIFY(PrintSettings::fromJson(old)->fitPages);
    dialog.close();
}

QTEST_MAIN(TestPrintFitting)
#include "test_print_fitting.moc"
