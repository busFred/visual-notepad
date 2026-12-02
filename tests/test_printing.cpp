// Printing: page layout, header and footer, page ranges, PDF output and the
// Print window. Set VN_SCREENSHOT_DIR to also save the window and a page.
#include "Commands.h"
#include "DocumentTab.h"
#include "MainWindow.h"
#include "PrefWidgets.h"
#include "Settings.h"
#include "Theme.h"
#include "editor/TextView.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFontMetricsF>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPageRanges>
#include <QPrintDialog>
#include <QPointer>
#include <QPrinter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

using namespace vn;
using namespace vn::print;

namespace {

PlainTextSource::Options textOptions(bool lineNumbers = false, bool wrap = true)
{
    PlainTextSource::Options options;
    options.font = theme::editorFont();
    options.pointSize = 10;
    options.lineNumbers = lineNumbers;
    options.wrap = wrap;
    return options;
}

PageSetup letter()
{
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::Letter);
    return setup;
}

QString numberedLines(int count, const QString &prefix = QStringLiteral("line "))
{
    QStringList lines;
    for (int i = 1; i <= count; ++i)
        lines.append(prefix + QString::number(i));
    return lines.join(u'\n') + u'\n';
}

int pdfPageCount(const QString &fileName)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly))
        return -1;
    const QByteArray data = file.readAll();
    if (!data.startsWith("%PDF"))
        return -1;
    static const QRegularExpression page(QStringLiteral("/Type\\s*/Page(?![s\\w])"));
    return int(QString::fromLatin1(data).count(page));
}

// Whether any pixel in `rect` of `image` is darker than light grey.
bool hasInk(const QImage &image, const QRect &rect)
{
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x) {
            if (qGray(image.pixel(x, y)) < 200)
                return true;
        }
    }
    return false;
}

} // namespace

class TestPrinting : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void pageCountAndLines();
    void longLinesWrap();
    void wordsWrapAtSpaces();
    void lineNumbersOnFirstVisualLine();
    void wrapOffClipsAtMargin();
    void tabsExpand();
    void finalLineBreak();
    void marginsAndOrientation();
    void headerAndFooterText();
    void headerAndFooterDrawn();
    void pageRanges();
    void currentPage();
    void defaultPaperByLocale();
    void pdfHasChosenPages();
    void selectionPrintsItsLines();
    void systemPrintPreset();
    void windowOpensFromActionWithSettings();
    void choicesAreRemembered();
    void previewFollowsChoices();
    void customRangeErrors();
    void largeFileIsFast();
    void screenshots();

private:
    PrintDialog *openDialog(const PrintDocument &document);
    QTemporaryDir m_dir;
};

void TestPrinting::initTestCase()
{
    QVERIFY(m_dir.isValid());
    Settings::instance().useFile(m_dir.filePath(QStringLiteral("settings.ini")));
    theme::apply(*qApp);
}

void TestPrinting::init()
{
    for (const char *k : {key::printHeader, key::printFooter, key::printLineNumbers, key::printWrap, key::printFontSize,
                          key::printMargins, key::printOrientation, key::fontFamily, key::fontSize})
        Settings::instance().reset(k);
}

void TestPrinting::cleanup()
{
    QList<QPointer<QWidget>> windows;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (qobject_cast<PrintDialog *>(w))
            windows.append(w);
    }
    qDeleteAll(windows);
}

PrintDialog *TestPrinting::openDialog(const PrintDocument &document)
{
    auto *dialog = new PrintDialog(document);
    // Fixed paper, whatever the printer here.
    auto *paper = dialog->findChild<QComboBox *>(QStringLiteral("paper"));
    paper->setCurrentIndex(paper->findData(int(QPageSize::Letter)));
    return dialog;
}

void TestPrinting::pageCountAndLines()
{
    const PageSetup setup = letter();
    QCOMPARE(setup.contentRect(), QRectF(72, 72, 612 - 144, 792 - 144));
    PlainTextSource source(numberedLines(200), textOptions());
    source.paginate(setup.contentRect().size());
    const QFontMetricsF metrics(source.layoutFont());
    const int perPage = int(648 * 20 / metrics.lineSpacing());
    QCOMPARE(source.linesPerPage(), perPage);
    QVERIFY2(perPage > 40 && perPage < 70, qPrintable(QString::number(perPage))); // About 54 at 10 pt
    QCOMPARE(source.pageCount(), (200 + perPage - 1) / perPage);
    QCOMPARE(source.pageText(0).constFirst(), QStringLiteral("line 1"));
    QCOMPARE(source.pageText(1).constFirst(), QStringLiteral("line %1").arg(perPage + 1));
    QCOMPARE(source.pageText(source.pageCount() - 1).constLast(), QStringLiteral("line 200"));

    // A bigger font, fewer lines a page.
    PlainTextSource::Options options = textOptions();
    options.pointSize = 14;
    source.setOptions(options);
    source.paginate(setup.contentRect().size());
    QVERIFY(source.linesPerPage() < perPage);

    // An empty document is one blank page.
    PlainTextSource empty(QString(), textOptions());
    empty.paginate(setup.contentRect().size());
    QCOMPARE(empty.pageCount(), 1);
}

void TestPrinting::longLinesWrap()
{
    const PageSetup setup = letter();
    PlainTextSource probe(QStringLiteral("x"), textOptions());
    probe.paginate(setup.contentRect().size());
    const qreal advance = QFontMetricsF(probe.layoutFont()).horizontalAdvance(u'x') / 20;
    const int perLine = int(probe.textWidth() / advance + 1e-6);
    QVERIFY(perLine > 60);

    // Exactly a line's worth fits; one more character wraps.
    PlainTextSource fits(QString(perLine, u'x'), textOptions());
    fits.paginate(setup.contentRect().size());
    QCOMPARE(fits.pageText(0).size(), 1);
    PlainTextSource over(QString(perLine + 1, u'x'), textOptions());
    over.paginate(setup.contentRect().size());
    QCOMPARE(over.pageText(0), QStringList({QString(perLine, u'x'), QStringLiteral("x")}));

    // No spaces: broken anywhere, nothing lost.
    const QString line(5 * perLine + 3, u'y');
    PlainTextSource source(line, textOptions());
    source.paginate(setup.contentRect().size());
    QCOMPARE(source.pageText(0).size(), 6);
    QCOMPARE(source.pageText(0).join(QString()), line);
}

void TestPrinting::wordsWrapAtSpaces()
{
    QString line;
    for (int i = 0; i < 60; ++i)
        line += QStringLiteral("word%1 ").arg(i);
    PlainTextSource source(line, textOptions());
    source.paginate(letter().contentRect().size());
    const QStringList printed = source.pageText(0);
    QVERIFY(printed.size() > 2);
    QCOMPARE(printed.join(QString()), line);
    const QFontMetricsF metrics(source.layoutFont());
    for (int i = 0; i + 1 < printed.size(); ++i) {
        QVERIFY2(printed.at(i).endsWith(u' '), qPrintable(printed.at(i))); // Breaks after a word
        QVERIFY(metrics.horizontalAdvance(printed.at(i).trimmed()) / 20 <= source.textWidth() + 0.01);
    }
}

void TestPrinting::lineNumbersOnFirstVisualLine()
{
    PlainTextSource probe(QStringLiteral("x"), textOptions(true));
    probe.paginate(letter().contentRect().size());
    const QString longLine(int(probe.textWidth() / (QFontMetricsF(probe.layoutFont()).horizontalAdvance(u'z') / 20)) * 2 + 5,
                           u'z');
    PlainTextSource source(QStringLiteral("short\n") + longLine + QStringLiteral("\nend"), textOptions(true));
    source.paginate(letter().contentRect().size());
    QCOMPARE(source.pageLineNumbers(0), QList<int>({1, 2, 0, 0, 3}));
    QVERIFY(source.textLeft() > 0);

    // A selection starting on line 41 counts from there.
    PlainTextSource::Options options = textOptions(true);
    options.firstLineNumber = 41;
    PlainTextSource selection(QStringLiteral("a\nb"), options);
    selection.paginate(letter().contentRect().size());
    QCOMPARE(selection.pageLineNumbers(0), QList<int>({41, 42}));

    // The numbers are drawn, right-aligned, in the gutter left of the text.
    const PageSetup setup = letter();
    const DocumentInfo info;
    const QImage page = renderPage(setup, info, source, 0, 612); // 1 px a point
    const int textLeft = 72 + int(source.textLeft());
    QVERIFY(hasInk(page, QRect(72, 72, textLeft - 72 - 4, 12)));
    // Nothing in the gutter beside the continuation lines.
    const qreal lineHeight = QFontMetricsF(source.layoutFont()).lineSpacing() / 20;
    QVERIFY(!hasInk(page, QRect(72, 72 + int(2 * lineHeight) + 1, textLeft - 72 - 4, int(lineHeight) - 2)));
}

void TestPrinting::wrapOffClipsAtMargin()
{
    const QString line(400, u'W');
    PlainTextSource source(line + QStringLiteral("\nnext"), textOptions(false, false));
    const PageSetup setup = letter();
    source.paginate(setup.contentRect().size());
    QCOMPARE(source.pageText(0), QStringList({line, QStringLiteral("next")}));
    const QImage page = renderPage(setup, DocumentInfo(), source, 0, 612);
    QVERIFY(hasInk(page, QRect(500, 72, 30, 12)));
    QVERIFY(!hasInk(page, QRect(541, 72, 612 - 541, 40)));
}

void TestPrinting::tabsExpand()
{
    PlainTextSource::Options options = textOptions();
    options.tabSize = 4;
    PlainTextSource source(QStringLiteral("\tA\n12\tB\nabcd\tC"), options);
    source.paginate(letter().contentRect().size());
    QCOMPARE(source.pageText(0), QStringList({QStringLiteral("    A"), QStringLiteral("12  B"),
                                              QStringLiteral("abcd    C")}));
    options.tabSize = 8;
    source.setOptions(options);
    source.paginate(letter().contentRect().size());
    QCOMPARE(source.pageText(0).constFirst(), QStringLiteral("        A"));
}

void TestPrinting::finalLineBreak()
{
    PlainTextSource source(QStringLiteral("a\nb\n"), textOptions(true));
    source.paginate(letter().contentRect().size());
    QCOMPARE(source.pageLineNumbers(0), QList<int>({1, 2}));
    PlainTextSource blank(QStringLiteral("a\n\n"), textOptions(true));
    blank.paginate(letter().contentRect().size());
    QCOMPARE(blank.pageLineNumbers(0), QList<int>({1, 2}));
}

void TestPrinting::marginsAndOrientation()
{
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::A4);
    QCOMPARE(setup.paperSize().toSize(), QSize(595, 842));
    setup.orientation = QPageLayout::Landscape;
    QCOMPARE(setup.paperSize().toSize(), QSize(842, 595));
    setup.margins = Margins::Wide;
    QCOMPARE(setup.contentRect(), QRectF(144, 72, setup.paperSize().width() - 288, setup.paperSize().height() - 144));
    setup.margins = Margins::Narrow;
    QCOMPARE(setup.margin(), QMarginsF(36, 36, 36, 36));
    QCOMPARE(marginsFromId(QStringLiteral("wide")), Margins::Wide);
    QCOMPARE(marginsFromId(QStringLiteral("bogus")), Margins::Normal);
}

void TestPrinting::headerAndFooterText()
{
    DocumentInfo info;
    info.name = QStringLiteral("notes.txt");
    info.path = QStringLiteral("/home/me/notes.txt");
    info.date = QDate(2026, 12, 2);
    const QString date = QStringLiteral("2026-12-02");
    QCOMPARE(headerText(Header::None, info).left, QString());
    QCOMPARE(headerText(Header::FileName, info).left, QStringLiteral("notes.txt"));
    QCOMPARE(headerText(Header::FileName, info).right, QString());
    QCOMPARE(headerText(Header::FileNameAndDate, info).left, QStringLiteral("notes.txt"));
    QCOMPARE(headerText(Header::FileNameAndDate, info).right, date);
    QCOMPARE(headerText(Header::FilePath, info).left, QDir::toNativeSeparators(info.path));
    QCOMPARE(headerText(Header::Date, info).left, QString());
    QCOMPARE(headerText(Header::Date, info).right, date);
    info.title = QStringLiteral("Notes on feasibility");
    QCOMPARE(headerText(Header::DocumentTitle, info).left, info.title);

    QCOMPARE(footerText(Footer::None, info, 2, 3), QString());
    QCOMPARE(footerText(Footer::PageNumber, info, 2, 3), QStringLiteral("Page 2"));
    QCOMPARE(footerText(Footer::PageOfTotal, info, 2, 3), QStringLiteral("Page 2 of 3"));
    QCOMPARE(footerText(Footer::FileNameAndPage, info, 2, 3), QStringLiteral("notes.txt · Page 2"));

    // An untitled file goes by its tab title.
    DocumentInfo untitled;
    untitled.name = QStringLiteral("Untitled");
    untitled.date = info.date;
    QCOMPARE(headerText(Header::FilePath, untitled).left, QStringLiteral("Untitled"));

    for (Header h : {Header::None, Header::FileName, Header::FileNameAndDate, Header::FilePath, Header::Date,
                     Header::DocumentTitle})
        QCOMPARE(headerFromId(headerId(h)), h);
    for (Footer f : {Footer::None, Footer::PageNumber, Footer::PageOfTotal, Footer::FileNameAndPage})
        QCOMPARE(footerFromId(footerId(f)), f);
}

void TestPrinting::headerAndFooterDrawn()
{
    PlainTextSource source(QStringLiteral("text"), textOptions());
    PageSetup setup = letter();
    source.paginate(setup.contentRect().size());
    DocumentInfo info;
    info.name = QStringLiteral("notes.txt");
    info.date = QDate(2026, 12, 2);
    // Header band: in the top margin, above the content. Footer: below it.
    const QRect headerLeft(72, 40, 150, 24);
    const QRect headerRight(540 - 150, 40, 150, 24);
    const QRect footer(306 - 60, 720 + 4, 120, 24);
    QImage page = renderPage(setup, info, source, 0, 612);
    QVERIFY(hasInk(page, headerLeft));
    QVERIFY(hasInk(page, headerRight));
    QVERIFY(hasInk(page, footer));
    setup.header = Header::None;
    setup.footer = Footer::None;
    page = renderPage(setup, info, source, 0, 612);
    QVERIFY(!hasInk(page, headerLeft));
    QVERIFY(!hasInk(page, headerRight));
    QVERIFY(!hasInk(page, footer));
}

void TestPrinting::pageRanges()
{
    QString error;
    QCOMPARE(parsePageRanges(QStringLiteral("1-3, 5"), 9, &error), QList<int>({0, 1, 2, 4}));
    QVERIFY(error.isEmpty());
    QCOMPARE(parsePageRanges(QStringLiteral(" 7- "), 9), QList<int>({6, 7, 8}));
    QCOMPARE(parsePageRanges(QStringLiteral("5,1-2,2"), 9), QList<int>({0, 1, 4}));
    QCOMPARE(parsePageRanges(QStringLiteral("2–3"), 9), QList<int>({1, 2})); // En dash
    for (const char *bad : {"a", "1-b", "0", "10", "5-2", "", " , ", "1-3-5", "-2"}) {
        error.clear();
        QVERIFY2(parsePageRanges(QString::fromUtf8(bad), 9, &error).isEmpty(), bad);
        QVERIFY2(!error.isEmpty(), bad);
    }
    parsePageRanges(QStringLiteral("12"), 9, &error);
    QCOMPARE(error, QStringLiteral("This document has 9 pages."));
}

void TestPrinting::currentPage()
{
    const QString text = numberedLines(300);
    PlainTextSource source(text, textOptions());
    source.paginate(letter().contentRect().size());
    const int perPage = source.linesPerPage();
    QCOMPARE(source.pageAt(0), 0);
    // The start of line perPage + 1 (from 1) is on the second page.
    const int lineStart = int(text.indexOf(QStringLiteral("line %1\n").arg(perPage + 1)));
    QCOMPARE(source.pageAt(lineStart), 1);
    QCOMPARE(source.pageAt(lineStart - 1), 0);
    QCOMPARE(source.pageAt(int(text.size())), source.pageCount() - 1);
}

void TestPrinting::defaultPaperByLocale()
{
    QCOMPARE(paperForLocale(QLocale(QLocale::English, QLocale::UnitedStates)).id(), QPageSize::Letter);
    QCOMPARE(paperForLocale(QLocale(QLocale::French, QLocale::Canada)).id(), QPageSize::Letter);
    QCOMPARE(paperForLocale(QLocale(QLocale::Spanish, QLocale::Mexico)).id(), QPageSize::Letter);
    QCOMPARE(paperForLocale(QLocale(QLocale::English, QLocale::UnitedKingdom)).id(), QPageSize::A4);
    QCOMPARE(paperForLocale(QLocale(QLocale::German, QLocale::Germany)).id(), QPageSize::A4);
    QVERIFY(defaultPaper().isValid());
}

void TestPrinting::pdfHasChosenPages()
{
    PrintDocument document;
    document.text = numberedLines(150);
    document.info.name = QStringLiteral("lines.txt");
    document.info.date = QDate(2026, 12, 2);
    PrintDialog *dialog = openDialog(document);
    const int total = dialog->source().pageCount();
    QCOMPARE(total, 3);

    const QString all = m_dir.filePath(QStringLiteral("all.pdf"));
    QString error;
    QVERIFY2(dialog->writePdf(all, &error), qPrintable(error));
    QVERIFY(QFileInfo(all).size() > 1000);
    QCOMPARE(pdfPageCount(all), total);

    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Custom)));
    dialog->findChild<QLineEdit *>(QStringLiteral("customPages"))->setText(QStringLiteral("1, 3"));
    QCOMPARE(dialog->pagesToPrint(), QList<int>({0, 2}));
    const QString some = m_dir.filePath(QStringLiteral("some.pdf"));
    QVERIFY(dialog->writePdf(some));
    QCOMPARE(pdfPageCount(some), 2);

    // The paper is the one chosen: Letter, 612 x 792 points.
    QFile file(some);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QRegularExpressionMatch box =
        QRegularExpression(QStringLiteral("/MediaBox \\[\\s*0 0 ([\\d.]+) ([\\d.]+)\\s*\\]")).match(QString::fromLatin1(file.readAll()));
    QVERIFY2(box.hasMatch(), "no MediaBox");
    QCOMPARE(qRound(box.captured(1).toDouble()), 612);
    QCOMPARE(qRound(box.captured(2).toDouble()), 792);

    // Untitled: in Documents; else beside the file.
    QCOMPARE(QFileInfo(dialog->suggestedPdfPath()).fileName(), QStringLiteral("lines.txt.pdf"));
    delete dialog;
    document.info.path = QStringLiteral("/tmp/some/lines.txt");
    dialog = openDialog(document);
    QCOMPARE(dialog->suggestedPdfPath(), QStringLiteral("/tmp/some/lines.pdf"));
    delete dialog;
}

void TestPrinting::selectionPrintsItsLines()
{
    PrintDocument document;
    document.text = numberedLines(200);
    document.selectionStart = int(document.text.indexOf(QStringLiteral("line 120\n")));
    document.selectionEnd = int(document.text.indexOf(QStringLiteral("line 125\n")));
    PrintDialog *dialog = openDialog(document);
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    const int selection = range->findData(int(PrintDialog::Range::Selection));
    QVERIFY(range->model()->flags(range->model()->index(selection, 0)) & Qt::ItemIsEnabled);
    range->setCurrentIndex(selection);
    const auto *source = dynamic_cast<const PlainTextSource *>(&dialog->source());
    QVERIFY(source);
    QCOMPARE(source->pageCount(), 1);
    // Up to the start of line 125: the line break ending 124 is the last.
    QCOMPARE(source->pageLineNumbers(0), QList<int>({120, 121, 122, 123, 124}));
    QCOMPARE(source->pageText(0).constLast(), QStringLiteral("line 124"));
    QCOMPARE(source->pageText(0).constFirst(), QStringLiteral("line 120"));
    delete dialog;

    // Without a selection the choice is greyed out.
    document.selectionStart = document.selectionEnd = 0;
    dialog = openDialog(document);
    range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    QVERIFY(!(range->model()->flags(range->model()->index(selection, 0)) & Qt::ItemIsEnabled));
    delete dialog;
}

void TestPrinting::systemPrintPreset()
{
    PrintDocument document;
    document.text = numberedLines(400);
    document.info.name = QStringLiteral("lines.txt");
    document.caretPosition = int(document.text.indexOf(QStringLiteral("line 120\n")));
    PrintDialog *dialog = openDialog(document);
    auto *orientation = dialog->findChild<QComboBox *>(QStringLiteral("orientation"));
    orientation->setCurrentIndex(orientation->findData(QStringLiteral("landscape")));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Custom)));
    dialog->findChild<QLineEdit *>(QStringLiteral("customPages"))->setText(QStringLiteral("1-2, 4"));
    const QList<int> chosen = dialog->pagesToPrint();
    QCOMPARE(chosen, QList<int>({0, 1, 3}));

    // The system window is set up with the choices (not shown here).
    {
        QPrinter printer(QPrinter::HighResolution);
        QPrintDialog system(&printer);
        dialog->prepareSystemPrint(printer, system);
        QCOMPARE(printer.pageLayout().orientation(), QPageLayout::Landscape);
        QCOMPARE(printer.pageLayout().pageSize().id(), QPageSize::Letter);
        QCOMPARE(printer.printRange(), QPrinter::PageRange);
        QCOMPARE(printer.pageRanges().toString(), QStringLiteral("1-2,4"));
        QCOMPARE(system.maxPage(), dialog->source().pageCount());
        QVERIFY(!system.testOption(QAbstractPrintDialog::PrintSelection));
    }

    // As the system window leaves it: the range left alone keeps the gap ...
    const auto printed = [&](QPrinter::PrintRange printRange, const QPageRanges &ranges) {
        const QString file = m_dir.filePath(QStringLiteral("system.pdf"));
        QPrinter printer(QPrinter::HighResolution);
        printer.setOutputFormat(QPrinter::PdfFormat);
        printer.setOutputFileName(file);
        printer.setPageSize(QPageSize(QPageSize::Letter));
        printer.setPageOrientation(QPageLayout::Landscape);
        printer.setPrintRange(printRange);
        printer.setPageRanges(ranges);
        if (!dialog->printWithSystemChoices(printer))
            return -1;
        return pdfPageCount(file);
    };
    QPageRanges asShown; // Linux shows the first to the last page
    asShown.addRange(1, 4);
    QCOMPARE(printed(QPrinter::PageRange, asShown), 3);
    // ... a changed one is obeyed, and All is all.
    QPageRanges changed;
    changed.addRange(2, 3);
    QCOMPARE(printed(QPrinter::PageRange, changed), 2);
    QCOMPARE(printed(QPrinter::AllPages, {}), dialog->source().pageCount());
    // The window's own choices are as they were.
    QCOMPARE(dialog->pagesToPrint(), chosen);
    delete dialog;
}

void TestPrinting::windowOpensFromActionWithSettings()
{
    QCOMPARE(command(QStringLiteral("file.print"))->defaults, QList<QKeySequence>({QKeySequence(QStringLiteral("Ctrl+P"))}));
    QCOMPARE(command(QStringLiteral("file.print"))->menuText, QStringLiteral("&Print…"));
    QVERIFY(shortcutConflicts(QStringLiteral("file.print")).isEmpty());

    Settings &settings = Settings::instance();
    settings.setValue(key::printHeader, QStringLiteral("date"));
    settings.setValue(key::printFooter, QStringLiteral("pageNumber"));
    settings.setValue(key::printLineNumbers, false);
    settings.setValue(key::printWrap, false);
    settings.setValue(key::printFontSize, 12);
    settings.setValue(key::printMargins, QStringLiteral("wide"));
    settings.setValue(key::printOrientation, QStringLiteral("landscape"));

    const QString path = m_dir.filePath(QStringLiteral("print me.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(numberedLines(80).toUtf8());
    file.close();

    MainWindow window;
    QAction *print = nullptr;
    for (QAction *a : window.actions()) {
        if (a->text() == command(QStringLiteral("file.print"))->menuText)
            print = a;
    }
    QVERIFY(print);
    QCOMPARE(print->shortcut(), QKeySequence(QStringLiteral("Ctrl+P")));
    QVERIFY(window.openFile(path));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(print->isEnabled());
    print->trigger();
    auto *dialog = window.findChild<PrintDialog *>();
    QVERIFY(dialog);
    QVERIFY(dialog->isVisible());
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("header"))->currentData().toString(), QStringLiteral("date"));
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("footer"))->currentData().toString(),
             QStringLiteral("pageNumber"));
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("fontSize"))->currentData().toInt(), 12);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("margins"))->currentData().toString(), QStringLiteral("wide"));
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("orientation"))->currentData().toString(),
             QStringLiteral("landscape"));
    QVERIFY(!dialog->findChild<QAbstractButton *>(QStringLiteral("lineNumbers"))->isChecked());
    QVERIFY(!dialog->findChild<QAbstractButton *>(QStringLiteral("wrap"))->isChecked());
    QCOMPARE(dialog->pageSetup().orientation, QPageLayout::Landscape);
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);
    // Selection is greyed: nothing is selected.
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    QVERIFY(!(range->model()->flags(range->model()->index(2, 0)) & Qt::ItemIsEnabled));
    dialog->findChild<QPushButton *>(QStringLiteral("cancel"))->click();
    QTRY_VERIFY(!window.findChild<PrintDialog *>());

    // Ctrl+P in the editor opens it too.
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    window.currentTab()->editor()->setFocus();
    QTest::keyClick(window.currentTab()->editor(), Qt::Key_P, Qt::ControlModifier);
    QTRY_VERIFY(window.findChild<PrintDialog *>());
    window.findChild<PrintDialog *>()->reject();
    QTRY_VERIFY(!window.findChild<PrintDialog *>());

    // With no tab open, there is nothing to print.
    QVERIFY(window.closeTabs(0, MainWindow::CloseScope::All));
    QVERIFY(!window.currentTab());
    QVERIFY(!print->isEnabled());
}

void TestPrinting::choicesAreRemembered()
{
    PrintDocument document;
    document.text = numberedLines(10);
    document.info.name = QStringLiteral("ten.txt");
    PrintDialog *dialog = openDialog(document);
    dialog->findChild<QComboBox *>(QStringLiteral("footer"))->setCurrentIndex(3);
    auto *size = dialog->findChild<QComboBox *>(QStringLiteral("fontSize"));
    size->setCurrentIndex(size->findData(8));
    dialog->findChild<QAbstractButton *>(QStringLiteral("wrap"))->setChecked(false);
    // Not until something is printed or saved.
    QCOMPARE(Settings::instance().number(key::printFontSize), 10);
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("ten.pdf"))));
    QCOMPARE(Settings::instance().number(key::printFontSize), 8);
    QCOMPARE(Settings::instance().text(key::printFooter), QStringLiteral("fileNameAndPage"));
    QVERIFY(!Settings::instance().flag(key::printWrap));
    delete dialog;

    dialog = openDialog(document);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("fontSize"))->currentData().toInt(), 8);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("footer"))->currentData().toString(),
             QStringLiteral("fileNameAndPage"));
    QVERIFY(!dialog->findChild<QAbstractButton *>(QStringLiteral("wrap"))->isChecked());
    delete dialog;
}

void TestPrinting::previewFollowsChoices()
{
    PrintDocument document;
    document.text = numberedLines(150);
    document.info.name = QStringLiteral("lines.txt");
    PrintDialog *dialog = openDialog(document);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    auto *label = dialog->findChild<QLabel *>(QStringLiteral("PrintPageLabel"));
    QCOMPARE(label->text(), QStringLiteral("Page 1 of 3"));
    QWidget *preview = dialog->findChild<QWidget *>(QStringLiteral("PrintPreview"));
    const QImage before = preview->grab().toImage();

    QSignalSpy changed(dialog, &PrintDialog::previewChanged);
    auto *size = dialog->findChild<QComboBox *>(QStringLiteral("fontSize"));
    size->setCurrentIndex(size->findData(16));
    QCOMPARE(changed.count(), 1);
    QVERIFY(label->text().endsWith(QStringLiteral(" of %1").arg(dialog->source().pageCount())));
    QVERIFY(dialog->source().pageCount() > 3);
    QVERIFY(preview->grab().toImage() != before);
    // The footer choice shows the real count.
    auto *footer = dialog->findChild<QComboBox *>(QStringLiteral("footer"));
    QCOMPARE(footer->itemText(footer->findData(QStringLiteral("pageOfTotal"))),
             QStringLiteral("Page 1 of %1").arg(dialog->source().pageCount()));

    // Next and previous page.
    auto *next = dialog->findChild<QWidget *>(QStringLiteral("nextPage"));
    auto *previous = dialog->findChild<QWidget *>(QStringLiteral("previousPage"));
    QVERIFY(!previous->isEnabled());
    QTest::mouseClick(next, Qt::LeftButton);
    QCOMPARE(dialog->previewPage(), 1);
    QVERIFY(label->text().startsWith(QStringLiteral("Page 2 of")));
    QVERIFY(previous->isEnabled());

    // Only the pages to print are stepped through.
    size->setCurrentIndex(size->findData(10));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Custom)));
    dialog->findChild<QLineEdit *>(QStringLiteral("customPages"))->setText(QStringLiteral("1, 3"));
    QCOMPARE(label->text(), QStringLiteral("Page 1 of 3 · 2 to print"));
    QTest::mouseClick(next, Qt::LeftButton);
    QCOMPARE(dialog->previewPage(), 2);
    QVERIFY(!next->isEnabled());
    delete dialog;
}

void TestPrinting::customRangeErrors()
{
    PrintDocument document;
    document.text = numberedLines(150);
    PrintDialog *dialog = openDialog(document);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    auto *custom = dialog->findChild<QLineEdit *>(QStringLiteral("customPages"));
    auto *error = dialog->findChild<QLabel *>(QStringLiteral("customPagesError"));
    auto *pdf = dialog->findChild<QPushButton *>(QStringLiteral("pdf"));
    auto *next = dialog->findChild<QPushButton *>(QStringLiteral("next"));
    QVERIFY(!custom->isVisible());
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Custom)));
    QVERIFY(custom->isVisible());
    // Nothing typed yet: no complaint, but nothing to print.
    QVERIFY(!error->isVisible());
    QVERIFY(!next->isEnabled());
    custom->setText(QStringLiteral("2-9"));
    QVERIFY(error->isVisible());
    QCOMPARE(error->text(), QStringLiteral("This document has 3 pages."));
    QVERIFY(!pdf->isEnabled());
    QVERIFY(!next->isEnabled());
    custom->setText(QStringLiteral("2-3"));
    QVERIFY(!error->isVisible());
    QVERIFY(pdf->isEnabled());
    QVERIFY(next->isEnabled());
    QCOMPARE(dialog->pagesToPrint(), QList<int>({1, 2}));
    // Current page: the caret's.
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::CurrentPage)));
    QCOMPARE(dialog->pagesToPrint(), QList<int>({0}));
    QVERIFY(!custom->isVisible());
    delete dialog;
}

void TestPrinting::largeFileIsFast()
{
    // 10,000 lines, most longer than a printed line, some with tabs.
    QString text;
    for (int i = 0; i < 10000; ++i) {
        text += (i % 7 == 0 ? QStringLiteral("\t") : QString())
                + QStringLiteral("%1 the quick brown fox jumps over the lazy dog; the quick brown fox jumps over it again\n")
                      .arg(i);
    }
    QElapsedTimer timer;
    timer.start();
    PlainTextSource source(text, textOptions(true, true));
    source.paginate(letter().contentRect().size());
    const qint64 wrapped = timer.restart();
    QVERIFY(source.pageCount() > 300);
    PlainTextSource unwrapped(text, textOptions(true, false));
    unwrapped.paginate(letter().contentRect().size());
    const qint64 clipped = timer.restart();
    const QImage page = renderPage(letter(), DocumentInfo(), source, source.pageCount() / 2, 800);
    const qint64 rendered = timer.restart();

    PrintDocument document;
    document.text = text;
    PrintDialog *dialog = openDialog(document);
    const qint64 opened = timer.restart();
    auto *size = dialog->findChild<QComboBox *>(QStringLiteral("fontSize"));
    size->setCurrentIndex(size->findData(11));
    const qint64 changed = timer.elapsed();
    delete dialog;
    qInfo("10k lines: wrapped %lld ms, not wrapped %lld ms, a page %lld ms, window %lld ms, new font size %lld ms",
          wrapped, clipped, rendered, opened, changed);
    // Generous for a Debug build on a slow machine; about a tenth of it here.
    QVERIFY2(wrapped < 2000, qPrintable(QString::number(wrapped)));
    QVERIFY2(clipped < 500, qPrintable(QString::number(clipped)));
    QVERIFY2(rendered < 500, qPrintable(QString::number(rendered)));
    QVERIFY2(changed < 2000, qPrintable(QString::number(changed)));
    QVERIFY(!page.isNull());
}

void TestPrinting::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("Set VN_SCREENSHOT_DIR to save the Print window and a page.");
    QVERIFY(QDir().mkpath(dir));
    QFile code(QStringLiteral(VN_SOURCE_DIR "/src/editor/FindBar.h"));
    QVERIFY(code.open(QIODevice::ReadOnly));
    PrintDocument document;
    document.text = QString::fromUtf8(code.readAll());
    document.info.name = QStringLiteral("FindBar.h");
    document.info.path = QStringLiteral(VN_SOURCE_DIR "/src/editor/FindBar.h");
    document.info.date = QDate::currentDate();
    PrintDialog *dialog = openDialog(document);
    dialog->findChild<QAbstractButton *>(QStringLiteral("lineNumbers"))->setChecked(true);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-window.png")));
    // A page at 150 dpi.
    const QImage page = renderPage(dialog->pageSetup(), document.info, dialog->source(), 0, 1275);
    QVERIFY(page.save(dir + QStringLiteral("/print-page.png")));
    // And as a PDF.
    QVERIFY(dialog->writePdf(dir + QStringLiteral("/print-text.pdf")));
    delete dialog;
}

QTEST_MAIN(TestPrinting)
#include "test_printing.moc"
