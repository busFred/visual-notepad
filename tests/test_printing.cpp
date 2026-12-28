// Printing: page layout, header and footer, page ranges, PDF output and the
// Print window. Set VN_SCREENSHOT_DIR to also save the window and a page.
#include "Commands.h"
#include "DocumentTab.h"
#include "MainWindow.h"
#include "PlainText.h"
#include "PrefWidgets.h"
#include "Settings.h"
#include "Theme.h"
#include "editor/TextView.h"
#include "markdown/BlockRenderer.h"
#include "markdown/DiagramDrawing.h"
#include "markdown/MathRenderer.h"
#include "markdown/RemoteImages.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"
#include "print/ReplacingFile.h"
#include "HeldPool.h"
#include "ThreadCpuTime.h"

#include <QAbstractButton>
#include <QAction>
#include <QBuffer>
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFontMetricsF>
#include <QImage>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QPageRanges>
#include <QPainter>
#include <QPrintDialog>
#include <QPointer>
#include <QPrinter>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextCursor>
#include <QTextDocumentFragment>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTcpServer>

#include "vn_core_bridge/lib.h"
#include <QTcpSocket>
#include <QBuffer>
#include <QJsonDocument>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QWheelEvent>

#include <functional>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <atomic>
#include <climits>
#include <filesystem>
#include <thread>

using namespace vn;
using namespace vn::print;

namespace {

// A symbolic link at `link` to `target`; false where one cannot be made
// (Windows without the right to; QFile::link makes a shortcut there, which
// is a file of its own when its name does not end in .lnk).
bool makeSymLink(const QString &target, const QString &link)
{
    std::error_code error;
    std::filesystem::create_symlink(std::filesystem::path(target.toStdU16String()),
                                    std::filesystem::path(link.toStdU16String()), error);
    return !error && QFileInfo(link).isSymbolicLink();
}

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

// The route diagram of the report that showed letters cut off in print.
const QString hutDiagram = QStringLiteral(
    "# Plan\n\n```mermaid\nflowchart LR\n  Hut --> Ridge --> Shoulder --> Scramble --> Summit\n"
    "  Summit --> East[East trail] --> Hut\n```\n");

// Lays `source` out for `size`, again until its diagrams are in.
bool paginateWithDiagrams(MarkdownSource &source, const QSizeF &size)
{
    source.paginate(size);
    QElapsedTimer timer;
    timer.start();
    while (source.isPending() && timer.elapsed() < 60000) {
        QTest::qWait(20);
        source.picturesArrived();
        source.paginate(size);
    }
    return !source.isPending();
}

// The page's diagram, in pixels of a page rendered `width` pixels wide.
QRect diagramRect(const MarkdownSource &source, const PageSetup &setup, int width)
{
    for (const MarkdownSource::Placed &placed : source.pageContents(0)) {
        if (placed.kind != md::RowKind::Picture)
            continue;
        const QRectF content = setup.contentRect();
        const qreal scale = width / setup.paperSize().width();
        return QRectF(content.left() * scale, (content.top() + placed.top) * scale, source.columnWidth() * scale,
                      placed.height * scale)
            .toAlignedRect();
    }
    return {};
}

// The streams of a PDF, decompressed (Qt compresses them with zlib).
QByteArray pdfStreams(const QByteArray &pdf)
{
    QByteArray all;
    qsizetype at = 0;
    while (true) {
        const qsizetype keyword = pdf.indexOf(">>\nstream\n", at);
        if (keyword < 0)
            break;
        const qsizetype start = keyword + 10;
        const qsizetype end = pdf.indexOf("\nendstream", start);
        if (end < 0)
            break;
        const qsizetype open = pdf.lastIndexOf("<<", keyword);
        QByteArray data = pdf.mid(start, end - start);
        if (pdf.mid(open, keyword - open).contains("/FlateDecode")) {
            // qUncompress wants the size first, which only has to be enough.
            const quint32 room = quint32(qMin<qsizetype>(64 * 1024 * 1024, data.size() * 64 + 1024));
            const char size[4] = {char(room >> 24), char(room >> 16), char(room >> 8), char(room)};
            data = qUncompress(QByteArray(size, 4) + data);
        }
        all += data;
        all += '\n';
        at = end;
    }
    return all;
}

MarkdownSource::Options markdownOptions(int columns = 1)
{
    MarkdownSource::Options options;
    options.columns = columns;
    return options;
}

// A paragraph of about `words` words, numbered so that it reads differently.
QString paragraph(int n, int words = 60)
{
    QStringList list;
    for (int i = 0; i < words; ++i)
        list.append(i % 9 == 0 ? QStringLiteral("p%1w%2").arg(n).arg(i) : QStringLiteral("lorem"));
    return list.join(u' ');
}

// Sections of a heading and paragraphs of varying length.
QString sections(int count)
{
    QString text;
    for (int i = 0; i < count; ++i) {
        text += QStringLiteral("## Section %1\n\n").arg(i);
        for (int k = 0; k < 1 + i % 3; ++k)
            text += paragraph(i * 10 + k, 30 + (i * 37 + k * 11) % 90) + QStringLiteral("\n\n");
    }
    return text;
}

QString table(int rows)
{
    QString text = QStringLiteral("| Method | Time (s) | Gap |\n|---|---:|---:|\n");
    for (int i = 0; i < rows; ++i)
        text += QStringLiteral("| Method %1 | %2.%3 | %4% |\n").arg(i).arg(i % 13).arg(i % 10).arg(i % 7);
    return text;
}

// A picture file (a gradient with a frame), `width` x `height` pixels.
QString makePicture(const QString &dir, int width, int height)
{
    QImage image(width, height, QImage::Format_RGB32);
    QPainter painter(&image);
    QLinearGradient gradient(0, 0, width, height);
    gradient.setColorAt(0, QColor(0x2f, 0x6f, 0xb8));
    gradient.setColorAt(1, QColor(0xe8, 0xa0, 0x3c));
    painter.fillRect(image.rect(), gradient);
    painter.setPen(QPen(Qt::black, 4));
    painter.drawRect(image.rect().adjusted(2, 2, -3, -3));
    painter.end();
    const QString path = QDir(dir).filePath(QStringLiteral("picture.png"));
    image.save(path);
    return path;
}

// The darkest and the mean grey of a part of an image.
std::pair<int, qreal> greys(const QImage &image, const QRect &rect)
{
    int darkest = 255;
    qint64 sum = 0;
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x) {
            const int g = qGray(image.pixel(x, y));
            darkest = qMin(darkest, g);
            sum += g;
        }
    }
    return {darkest, qreal(sum) / (rect.width() * rect.height())};
}

// Answers the next message box with `button` (and keeps its text in *text).
void answerNextBox(QObject *context, QMessageBox::StandardButton button, QString *text = nullptr)
{
    auto *timer = new QTimer(context);
    timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, button, text] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box)
            return;
        if (text)
            *text = box->text();
        timer->stop();
        timer->deleteLater();
        if (QAbstractButton *b = box->button(button))
            b->click();
        else
            box->reject();
    });
    timer->start();
}

QByteArray fileBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A Mermaid diagram no earlier test drew (so it is drawn on another thread).
QString freshDiagram()
{
    static int n = 0;
    return QStringLiteral("```mermaid\nflowchart LR\n  Fresh%1-->Paper%2\n```\n").arg(++n).arg(QDateTime::currentMSecsSinceEpoch());
}

// A Mermaid diagram no earlier test drew that takes merman a while (some
// 0.5 s of work in a Debug build).
QString slowDiagram()
{
    static int n = 0;
    const QString tag = QStringLiteral("S%1x%2").arg(++n).arg(QDateTime::currentMSecsSinceEpoch());
    QString code = QStringLiteral("```mermaid\nflowchart TD\n");
    for (int i = 0; i < 400; ++i)
        code += QStringLiteral("  %1n%2[Step %2] -->|go %2| %1n%3\n").arg(tag).arg(i).arg(i + 1);
    return code + QStringLiteral("```\n");
}

PrintDocument markdownDocument(const QString &text, const QString &path = {});

// 2,000 blocks: headings, paragraphs with inline math, lists, code, tables, equations.
QString largeMarkdown()
{
    QString text;
    for (int i = 0; i < 400; ++i) {
        text += QStringLiteral("## Part %1\n\n").arg(i);
        text += paragraph(i, 40) + QStringLiteral(" with $x_%1^2 + y$ inline.\n\n").arg(i);
        text += QStringLiteral("- one %1\n- two\n- three\n\n").arg(i);
        if (i % 2)
            text += QStringLiteral("```cpp\nint f%1(int x) {\n    return x * %1;\n}\n```\n\n").arg(i);
        else
            text += table(4) + u'\n';
        text += i % 5 == 0 ? QStringLiteral("$$\n\\sum_{k=1}^{%1} k = \\frac{n(n+1)}{2}\n$$\n\n").arg(i)
                           : paragraph(i + 1000, 25) + QStringLiteral("\n\n");
    }
    return text;
}

// Whether two sources show the same blocks in the same places on the same pages.
bool samePages(const MarkdownSource &a, const MarkdownSource &b)
{
    if (a.pageCount() != b.pageCount())
        return false;
    for (int page = 0; page < a.pageCount(); ++page) {
        const QList<MarkdownSource::Placed> x = a.pageContents(page);
        const QList<MarkdownSource::Placed> y = b.pageContents(page);
        if (x.size() != y.size())
            return false;
        for (qsizetype i = 0; i < x.size(); ++i) {
            const MarkdownSource::Placed &p = x.at(i);
            const MarkdownSource::Placed &q = y.at(i);
            if (p.column != q.column || p.firstLine != q.firstLine || p.lastLine != q.lastLine || p.kind != q.kind
                || p.whole != q.whole || p.repeatHeader != q.repeatHeader || p.top != q.top || p.height != q.height)
                return false;
        }
    }
    return true;
}

// Pictures on 127.0.0.1: /slow/... after `delay` ms, /hang/... never.
class PictureServer : public QObject
{
public:
    PictureServer()
    {
        QImage image(400, 300, QImage::Format_RGB32);
        image.fill(Qt::darkBlue);
        QBuffer buffer(&m_png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        QVERIFY(m_server.listen(QHostAddress::LocalHost, 0));
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                socket->setParent(&m_server);
                auto buffer = std::make_shared<QByteArray>();
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                    buffer->append(socket->readAll());
                    if (!buffer->contains("\r\n\r\n"))
                        return;
                    const QString path = QString::fromLatin1(buffer->left(buffer->indexOf("\r\n")).split(' ').value(1));
                    buffer->clear();
                    requests.append(path);
                    if (path.startsWith(QLatin1String("/slow/"))) {
                        QTimer::singleShot(delay, socket, [this, socket] {
                            socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: image/png\r\nContent-Length: "
                                          + QByteArray::number(m_png.size()) + "\r\n\r\n" + m_png);
                            socket->disconnectFromHost();
                        });
                    }
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }
    QString url(const QString &path) const
    {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }
    QStringList requests;
    int delay = 300;

private:
    QTcpServer m_server;
    QByteArray m_png;
};

// A Print window owned by the test's scope: deleted when the scope ends,
// however it ends (a failed check returns early), and with it every timer
// made for it; or before, if it deletes itself (WA_DeleteOnClose).
class TestDialog
{
public:
    explicit TestDialog(PrintDialog *dialog)
        : m_dialog(dialog)
    {
    }
    ~TestDialog() { delete m_dialog; }
    TestDialog(const TestDialog &) = delete;
    TestDialog &operator=(const TestDialog &) = delete;
    void reset(PrintDialog *dialog = nullptr)
    {
        delete m_dialog;
        m_dialog = dialog;
    }
    PrintDialog *get() const { return m_dialog; }
    PrintDialog *data() const { return m_dialog; }
    PrintDialog *operator->() const { return m_dialog; }
    PrintDialog &operator*() const { return *m_dialog; }
    operator PrintDialog *() const { return m_dialog; }

private:
    QPointer<PrintDialog> m_dialog;
};

// Answers each message box that comes up with `answer`, until it returns false.
void answerBoxes(QObject *context, std::function<bool(QMessageBox *)> answer)
{
    auto *timer = new QTimer(context);
    timer->setInterval(20);
    auto last = std::make_shared<QPointer<QMessageBox>>();
    QObject::connect(timer, &QTimer::timeout, timer, [timer, answer, last] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box || box == *last)
            return;
        *last = box;
        if (!answer(box)) {
            timer->stop();
            timer->deleteLater();
        }
    });
    timer->start();
}

// Answers the question about pictures still downloading with Print
// Without: its one destructive button, clicked if there is exactly one (and
// true); else the box is cancelled.
bool printWithout(QMessageBox *box)
{
    QList<QAbstractButton *> destructive;
    for (QAbstractButton *button : box->buttons()) {
        if (box->buttonRole(button) == QMessageBox::DestructiveRole)
            destructive.append(button);
    }
    if (destructive.size() != 1 || !destructive.constFirst()->text().startsWith(QStringLiteral("Print Without"))) {
        box->reject();
        return false;
    }
    destructive.constFirst()->click();
    return true;
}

QAbstractButton *buttonNamed(QMessageBox *box, const QString &text)
{
    for (QAbstractButton *button : box->buttons()) {
        if (button->text() == text)
            return button;
    }
    return nullptr;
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
    void marginsNeverExceedThePaper();
    void longLinesWrap();
    void veryLongLinesWrap();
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

    void markdownHeadingNotLastInColumn();
    void markdownTableRepeatsHeader();
    void markdownPictureMovesWhole();
    void markdownTwoColumns();
    void markdownWideTableFits();
    void markdownLinkAddresses();
    void linkAddressesOfUnclosedLinks();
    void markdownTextSize();
    void markdownDarkColorsPrintOnWhite();
    void markdownWindow();
    void markdownSourceText();
    void markdownPdf();
    void latexAlgorithmPdf();
    void selectedAlgorithmKeepsItsStyle();
    void markdownCurrentPage();
    void markdownLargeIsFast();
    void longDocumentKeepsOrderOnce();
    void markdownScreenshots();

    // Review fixes.
    void waitKeepsWindowSafe();
    void selectionDiagramsWaitedForSystemPrint();
    void saveAsPdfAsksBeforeReplacing();
    void failedPdfKeepsOldFile();
    void systemPrintKeepsGappedRange();
    void blankLinesAddNothingOnPaper();
    void systemPrintCurrentPageAfterRelayout();
    void systemPrintWaitsForLayout();
    void systemPrintSelectionIsTheJob();
    void systemPrintOrderAndCopies();
    void cupsPageChoices();
    void markdownCurrentPageWithLinkAddresses();
    void currentPageInWrappedLine();
    void markdownCurrentPageInParagraph();
    void typingRangeDoesNotLayOutAgain();
    void footerNameWithPlaceholder();
    void paperIsRemembered();
    void markdownHeightChangeKeepsBlocks();
    void markdownLinkAddressesRenderOnlyLinks();
    void markdownWindowLaysOutInSteps();
    void webPicturesDownloadForPrinting();
    void printingWaitsForDiagrams();
    void textBesideADiagramWaitsForItsPicture();
    void picturesInAreLaidOutBeforeTheyAreAnnounced();
    void printWithoutPicturesStillWaitsForDiagrams();
    void printingWaitsForDiagramsDrawnAgain();
    void printingStoppedWhileWaitingSendsNothing();
    void onlyPagesThatMayWaitAreDrawnAhead();
    void keptPagesPrintTheirDiagrams();
    void keptPagesGoWhenParsedAgain();
    void stagedPagesPrintAsPainted();
    void largePrinterJobsStayWithinTheLimit();
    void printingSendsNothingWhenAPageCannotBeDrawnAhead();
    void cancelWhilePrintingWaitsCallsTheDiagramOff();
    void webPicturesWaitAsks();
    void webPicturesCountAsHeld();
    void waitingLaysOutOnlyOnArrival();
    void selectionKeepsDefinitions();
    void selectionOfManyNotesAndItemsIsQuick();
    void diagramsPrintAsShapes();
    void graphvizDiagramsPrintAsShapes();
    void diagramPicturesDecodedOnce();
    void diagramShapesDrawnInsideTheirClips();
    void diagramPreviewKeepsThinLines();
    void photoPreviewKeepsThinLines();
    void darkDiagramsPrintLight();
    void diagramTextSizeIsInPoints();
    void diagramTextSizeChangesThePrintedDiagram();

    // The tabbed window (stage A).
    void tabsOnlyInThePrintWindow();
    void windowSizedFromTheScreen();
    void optionsScrollWhenShort();
    void plainTextKeepsOnePage();
    void previewZooms();
    void previewMemoryIsBounded();
    void codeLineNumbers();
    void codeLongLines();
    void codeColoursAndShading();
    void footnoteAtThePageFootWaitsForItsFormula();
    void equationNumbers();
    void pageBreaks();
    void frontMatterAndTaskBoxes();
    void textSizes();
    void headerAndFooterIgnoreTheUiFont();
    void textSizesInTheWindow();
    void settingsFileRoundTrip();
    void startFromSettingsFiles();
    void settingsFileNamesShowAsText();
    void askToSaveSettings();
    void settingsFilesStayTheDocuments();
    void settingsFilesAreReadSafely();
    void newerSettingsFilesAreKept();
    void newerSettingsFileWrittenMeanwhileIsKept();
    void settingsTooLargeAreNotSaved();
    void settingsVersionsRunOut();
    void pdfNotWrittenThroughLink();
    void pdfNotWrittenThroughLinkMadeWhileWaiting();
    void printToFileNotThroughLink();
    void pdfKeepsPermissions();
    void replacingFile_data();
    void replacingFile();
    void printWaitWindowGone();
    void windowGoneWhilePagesWait();
    void cancelWhilePagesWaitLetsKeptPagesGo();
    void printWindowScreenshots();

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
                          key::printMargins, key::printOrientation, key::fontFamily, key::fontSize,
                          key::printMarkdownHeader, key::printMarkdown, key::printColumns, key::printLinkAddresses,
                          key::printTextSize, key::printPaper, key::printMore})
        Settings::instance().reset(k);
}

void TestPrinting::cleanup()
{
    // Nothing a test sets going outlives it, to reach its locals when they
    // are gone: its timers are its windows' (deleted here), not the test
    // object's.
    const QList<QTimer *> timers = findChildren<QTimer *>(Qt::FindDirectChildrenOnly);
    const bool running = std::any_of(timers.begin(), timers.end(), [](const QTimer *timer) { return timer->isActive(); });
    qDeleteAll(timers);
    QVERIFY2(!running, "a timer of the test object outlives its test");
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

// Margins larger than the paper (a settings file naming tiny paper with
// wide margins, or a printer's tiny paper) are narrowed: the text keeps
// room on the page, and prints.
void TestPrinting::marginsNeverExceedThePaper()
{
    const auto setupOf = [](QPageSize::PageSizeId id, Margins margins, QPageLayout::Orientation orientation) {
        PageSetup setup;
        setup.paper = QPageSize(id);
        setup.margins = margins;
        setup.orientation = orientation;
        return setup;
    };
    const QList<Margins> allMargins = {Margins::Narrow, Margins::Normal, Margins::Wide};
    const QList<QPageLayout::Orientation> orientations = {QPageLayout::Portrait, QPageLayout::Landscape};
    // Usual papers: the margins as chosen.
    for (const QPageSize::PageSizeId id : {QPageSize::A4, QPageSize::Letter, QPageSize::Legal, QPageSize::A5}) {
        for (const QPageLayout::Orientation orientation : orientations) {
            QCOMPARE(setupOf(id, Margins::Narrow, orientation).margin(), QMarginsF(36, 36, 36, 36));
            QCOMPARE(setupOf(id, Margins::Normal, orientation).margin(), QMarginsF(72, 72, 72, 72));
            QCOMPARE(setupOf(id, Margins::Wide, orientation).margin(), QMarginsF(144, 72, 144, 72));
        }
    }
    // Any paper: room for the text, inside the paper.
    for (int id = 0; id <= int(QPageSize::LastPageSize); ++id) {
        if (QPageSize::PageSizeId(id) == QPageSize::Custom)
            continue;
        for (const Margins margins : allMargins) {
            for (const QPageLayout::Orientation orientation : orientations) {
                const PageSetup setup = setupOf(QPageSize::PageSizeId(id), margins, orientation);
                const QRectF content = setup.contentRect();
                const QString what = QPageSize::key(QPageSize::PageSizeId(id)) + u' ' + marginsId(margins);
                QVERIFY2(content.width() > 0 && content.height() > 0, qPrintable(what));
                QVERIFY2(QRectF(QPointF(0, 0), setup.paperSize()).contains(content), qPrintable(what));
            }
        }
    }
    // A10 with wide margins, from a settings file: the text prints.
    PrintDocument document;
    document.text = QStringLiteral("Hi\nthere\n");
    document.info.name = QStringLiteral("tiny.txt");
    TestDialog dialog(openDialog(document));
    PrintSettings tiny = dialog->settings();
    tiny.paper = QStringLiteral("A10");
    tiny.margins = QStringLiteral("wide");
    dialog->applySettings(tiny);
    QCOMPARE(dialog->pageSetup().paper.id(), QPageSize::A10);
    QCOMPARE(dialog->pageSetup().margins, Margins::Wide);
    QTRY_VERIFY(dialog->source().isComplete());
    QVERIFY(dialog->source().pageCount() > 0);
    const PageSetup setup = dialog->pageSetup();
    const QImage page = renderPage(setup, document.info, dialog->source(), 0, 400);
    const qreal scale = 400 / setup.paperSize().width();
    const QRectF content = setup.contentRect();
    QVERIFY(hasInk(page, QRect(int(content.left() * scale), int(content.top() * scale),
                               qMax(1, int(content.width() * scale)), qMax(1, int(content.height() * scale)))));
    dialog.reset();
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

// A line of a megabyte (a minified file, a log) wraps in time in
// proportion to its length (one of a million characters took 8.8 s on
// open and at every change), and a long line of other than ASCII is not
// taken to fit (Qt's widths overflowed past some 150 000 characters: the
// line printed as one, cut off at the margin, or over pages of nothing).
void TestPrinting::veryLongLinesWrap()
{
    const QSizeF content = letter().contentRect().size();
    // Never more than this many characters measured at once.
    constexpr qsizetype most = 16384;
    const auto words = [](qsizetype size, const QString &word) {
        QString line;
        line.reserve(size + word.size());
        while (line.size() < size)
            line += word;
        line.truncate(size);
        return line;
    };
    // All the printed lines, joined: the line, nothing lost or repeated.
    const auto printed = [](const PlainTextSource &source) {
        QString all;
        for (int page = 0; page < source.pageCount(); ++page)
            all += source.pageText(page).join(QString());
        return all;
    };
    struct Case
    {
        const char *name;
        QString line;
    };
    const Case cases[] = {
        {"ASCII words", words(1000000, QStringLiteral("lorem ipsum dolor sit amet "))},
        {"ASCII, no spaces", QString(300000, u'x')},
        {"accented words", words(200000, QStringLiteral("éléphant à côté "))},
        {"CJK", QString(200000, QChar(0x6F22))},
    };
    QStringList failures;
    const auto check = [&](bool ok, const char *name, const char *what) {
        if (!ok)
            failures.append(QStringLiteral("%1: %2").arg(QLatin1String(name), QLatin1String(what)));
    };
    for (const Case &c : cases) {
        QElapsedTimer timer;
        timer.start();
        PlainTextSource source(c.line, textOptions());
        source.paginate(content);
        const qint64 took = timer.elapsed();
        const QFontMetricsF metrics(source.layoutFont());
        const qreal width = source.textWidth() * 20;
        qreal widest = 0;
        int lines = 0;
        for (int page = 0; page < source.pageCount(); ++page) {
            for (const QString &shown : source.pageText(page)) {
                ++lines;
                widest = qMax(widest, metrics.horizontalAdvance(shown.trimmed()));
            }
        }
        qInfo("%s: %lld characters, %d lines on %d pages, %lld ms; measured %lld characters, at most %lld at once",
              c.name, qint64(c.line.size()), lines, source.pageCount(), took, source.measuredChars(),
              qint64(source.longestMeasured()));
        check(source.longestMeasured() <= most, c.name, "measured too much at once");
        check(source.measuredChars() <= 3 * c.line.size(), c.name, "measured too much");
        check(widest <= width + 0.5, c.name, "a line wider than the page");
        check(lines > 1, c.name, "one line");
        check(printed(source) == c.line, c.name, "not the line");
    }
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("; "))));

    // Wrapped where laying the whole line out at once wraps it.
    const QString line = words(30000, QStringLiteral("a quick brown fox jumps; über ein Faß 漢字 "));
    PlainTextSource source(line, textOptions());
    source.paginate(content);
    QStringList expected;
    QTextLayout layout(line, source.layoutFont());
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(option);
    layout.beginLayout();
    for (QTextLine textLine = layout.createLine(); textLine.isValid(); textLine = layout.createLine()) {
        textLine.setLineWidth(source.textWidth() * 20);
        expected.append(line.mid(textLine.textStart(), textLine.textLength()));
    }
    layout.endLayout();
    QStringList got;
    for (int page = 0; page < source.pageCount(); ++page)
        got += source.pageText(page);
    QCOMPARE(got.size(), expected.size());
    QCOMPARE(got, expected);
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
    TestDialog dialog(openDialog(document));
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
    dialog.reset();
    document.info.path = QStringLiteral("/tmp/some/lines.txt");
    dialog.reset(openDialog(document));
    QCOMPARE(dialog->suggestedPdfPath(), QStringLiteral("/tmp/some/lines.pdf"));
    dialog.reset();
}

void TestPrinting::selectionPrintsItsLines()
{
    PrintDocument document;
    document.text = numberedLines(200);
    document.selectionStart = int(document.text.indexOf(QStringLiteral("line 120\n")));
    document.selectionEnd = int(document.text.indexOf(QStringLiteral("line 125\n")));
    TestDialog dialog(openDialog(document));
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
    dialog.reset();

    // Without a selection the choice is greyed out.
    document.selectionStart = document.selectionEnd = 0;
    dialog.reset(openDialog(document));
    range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    QVERIFY(!(range->model()->flags(range->model()->index(selection, 0)) & Qt::ItemIsEnabled));
    dialog.reset();
}

void TestPrinting::systemPrintPreset()
{
    PrintDocument document;
    document.text = numberedLines(400);
    document.info.name = QStringLiteral("lines.txt");
    document.caretPosition = int(document.text.indexOf(QStringLiteral("line 120\n")));
    TestDialog dialog(openDialog(document));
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
    dialog.reset();
}

void TestPrinting::windowOpensFromActionWithSettings()
{
    QCOMPARE(command(QStringLiteral("file.print"))->defaults, QList<QKeySequence>({QKeySequence(QStringLiteral("Ctrl+P"))}));
    QCOMPARE(command(QStringLiteral("file.print"))->menuText, QStringLiteral("Save as &PDF / Print…"));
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
    // The command and the window say that it also saves a PDF.
    QCOMPARE(dialog->windowTitle(), QStringLiteral("Save as PDF / Print"));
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
    TestDialog dialog(openDialog(document));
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
    dialog.reset();

    dialog.reset(openDialog(document));
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("fontSize"))->currentData().toInt(), 8);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("footer"))->currentData().toString(),
             QStringLiteral("fileNameAndPage"));
    QVERIFY(!dialog->findChild<QAbstractButton *>(QStringLiteral("wrap"))->isChecked());
    dialog.reset();
}

void TestPrinting::previewFollowsChoices()
{
    PrintDocument document;
    document.text = numberedLines(150);
    document.info.name = QStringLiteral("lines.txt");
    TestDialog dialog(openDialog(document));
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
    dialog.reset();
}

void TestPrinting::customRangeErrors()
{
    PrintDocument document;
    document.text = numberedLines(150);
    TestDialog dialog(openDialog(document));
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
    // What was typed is quoted as it is.
    custom->setText(QStringLiteral("<b>2</b>"));
    QCOMPARE(error->text(), QStringLiteral("“<b>2</b>” is not a page or a range of pages, such as 1-3, 5."));
    QCOMPARE(error->textFormat(), Qt::PlainText);
    custom->setText(QStringLiteral("2-3"));
    QVERIFY(!error->isVisible());
    QVERIFY(pdf->isEnabled());
    QVERIFY(next->isEnabled());
    QCOMPARE(dialog->pagesToPrint(), QList<int>({1, 2}));
    // Current page: the caret's.
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::CurrentPage)));
    QCOMPARE(dialog->pagesToPrint(), QList<int>({0}));
    QVERIFY(!custom->isVisible());
    dialog.reset();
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
    ThreadCpuTimer timer; // (This thread's processor time: a busy machine does not stretch it.)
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
    TestDialog dialog(openDialog(document));
    const qint64 opened = timer.restart();
    auto *size = dialog->findChild<QComboBox *>(QStringLiteral("fontSize"));
    size->setCurrentIndex(size->findData(11));
    const qint64 changed = timer.elapsed();
    dialog.reset();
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
    TestDialog dialog(openDialog(document));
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
    dialog.reset();
}

// Markdown ------------------------------------------------------------------

void TestPrinting::markdownHeadingNotLastInColumn()
{
    for (const int columns : {1, 2}) {
        MarkdownSource source(sections(60), markdownOptions(columns));
        source.paginate(letter().contentRect().size());
        QVERIFY(source.pageCount() > 3);
        int headings = 0;
        for (int page = 0; page < source.pageCount(); ++page) {
            const QList<MarkdownSource::Placed> placed = source.pageContents(page);
            QVERIFY(!placed.isEmpty());
            for (int c = 0; c < columns; ++c) {
                QList<MarkdownSource::Placed> column;
                for (const MarkdownSource::Placed &p : placed) {
                    if (p.column == c)
                        column.append(p);
                }
                if (column.isEmpty())
                    continue;
                // A heading is never the last thing in a column (unless alone).
                QVERIFY2(column.size() == 1 || column.constLast().kind != md::RowKind::Heading,
                         qPrintable(QStringLiteral("page %1 column %2").arg(page + 1).arg(c + 1)));
                // Nothing goes past the column's bottom.
                QVERIFY(column.constLast().top + column.constLast().height <= letter().contentRect().height() + 0.5);
                for (const MarkdownSource::Placed &p : std::as_const(column))
                    headings += p.kind == md::RowKind::Heading;
            }
        }
        QCOMPARE(headings, 60);
    }
}

void TestPrinting::markdownTableRepeatsHeader()
{
    const QString text = QStringLiteral("# Results\n\n") + paragraph(1, 200) + QStringLiteral("\n\n") + table(80)
                         + QStringLiteral("\nAfter the table.\n");
    MarkdownSource source(text, markdownOptions());
    source.paginate(letter().contentRect().size());
    QVERIFY(source.pageCount() >= 2);
    QList<MarkdownSource::Placed> parts;
    for (int page = 0; page < source.pageCount(); ++page) {
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (p.kind == md::RowKind::Table)
                parts.append(p);
        }
    }
    // Cut between pages: the first part has the header, the next repeat it
    // at the top of their column.
    QVERIFY(parts.size() >= 2);
    QVERIFY(!parts.first().repeatHeader);
    QVERIFY(!parts.first().whole);
    for (qsizetype i = 1; i < parts.size(); ++i) {
        QVERIFY(parts[i].repeatHeader);
        QCOMPARE(parts[i].top, 0.0);
    }
}

void TestPrinting::markdownPictureMovesWhole()
{
    QTemporaryDir dir;
    makePicture(dir.path(), 1200, 900);
    // Text that leaves less room on the first page than the picture needs.
    QString text = QStringLiteral("# Pictures\n\n");
    for (int i = 0; i < 5; ++i)
        text += paragraph(i, 70) + QStringLiteral("\n\n");
    text += QStringLiteral("![A gradient](picture.png)\n\nAfter the picture.\n");
    MarkdownSource::Options options = markdownOptions();
    options.baseDirectory = dir.path();
    MarkdownSource source(text, options);
    source.paginate(letter().contentRect().size());
    int found = 0;
    for (int page = 0; page < source.pageCount(); ++page) {
        const QList<MarkdownSource::Placed> placed = source.pageContents(page);
        for (const MarkdownSource::Placed &p : placed) {
            if (p.kind != md::RowKind::Picture)
                continue;
            ++found;
            QVERIFY(p.whole);
            // On the page after the text, at its top: it did not fit below it.
            QCOMPARE(page, 1);
            QCOMPARE(p.top, 0.0);
            // Scaled to the column's width (the picture is wider), its shape kept.
            QVERIFY(p.height > 300);
        }
    }
    QCOMPARE(found, 1);
    // The text before it ends on the first page with room to spare.
    const QList<MarkdownSource::Placed> first = source.pageContents(0);
    QVERIFY(first.constLast().top + first.constLast().height < letter().contentRect().height() - 100);
}

void TestPrinting::markdownTwoColumns()
{
    MarkdownSource one(sections(30), markdownOptions(1));
    MarkdownSource two(sections(30), markdownOptions(2));
    const QSizeF size = letter().contentRect().size();
    one.paginate(size);
    two.paginate(size);
    // A column is half the width, less the gap of a quarter inch.
    QCOMPARE(two.columnWidth(), (size.width() - 18) / 2);
    QCOMPARE(one.columnWidth(), size.width());
    // Left column first, then the right: in source order.
    const QList<MarkdownSource::Placed> page = two.pageContents(0);
    QVERIFY(std::any_of(page.begin(), page.end(), [](const auto &p) { return p.column == 1; }));
    for (qsizetype i = 1; i < page.size(); ++i) {
        QVERIFY(page[i].column >= page[i - 1].column);
        QVERIFY(page[i].firstLine >= page[i - 1].firstLine);
    }
    // Narrow columns take about as many pages as wide ones, not twice as many.
    QVERIFY(two.pageCount() <= one.pageCount() + 2);
}

void TestPrinting::markdownWideTableFits()
{
    // Ten columns of long words: wider than a column of two, so drawn smaller.
    QString text = QStringLiteral("|");
    for (int c = 0; c < 10; ++c)
        text += QStringLiteral(" Heading%1 |").arg(c);
    text += QStringLiteral("\n|") + QStringLiteral("---|").repeated(10) + u'\n';
    for (int r = 0; r < 6; ++r) {
        text += u'|';
        for (int c = 0; c < 10; ++c)
            text += QStringLiteral(" Supercalifragilistic%1 |").arg(r * 10 + c);
        text += u'\n';
    }
    MarkdownSource source(text, markdownOptions(2));
    const PageSetup setup = letter();
    source.paginate(setup.contentRect().size());
    // (Too wide even at the smallest text: by itself it would go on pages
    // of its own, split. Asked to shrink to fit:)
    QCOMPARE(source.items().size(), 1);
    ItemChoices shrink;
    shrink.id = source.items().first().id;
    shrink.fit = TableFit::Shrink;
    MarkdownSource::Options options = markdownOptions(2);
    options.items = {shrink};
    source.setOptions(options);
    source.paginate(setup.contentRect().size());
    const QList<MarkdownSource::Placed> placed = source.pageContents(0);
    QCOMPARE(placed.size(), 1);
    QCOMPARE(placed.first().kind, md::RowKind::Table);
    // Its right border is inside the column: a line down the table's height
    // just left of the column's edge (at 2 pixels a point).
    const QImage page = renderPage(setup, DocumentInfo(), source, 0, 1224);
    const qreal right = 72 + source.columnWidth();
    // (The middle of the block: the room for a strip is above the table, a gap below.)
    const int top = qRound((72 + placed.first().top + placed.first().height * 0.4) * 2);
    const int bottom = qRound((72 + placed.first().top + placed.first().height * 0.7) * 2);
    QVERIFY(bottom > top + 10);
    int best = 0;
    for (int x = qRound(right * 2) - 12; x <= qRound(right * 2); ++x) {
        int lined = 0;
        for (int y = top; y <= bottom; ++y)
            lined += qGray(page.pixel(x, y)) < 252; // (A hairline, scaled down with it.)
        best = qMax(best, lined);
    }
    QVERIFY2(best > (bottom - top) * 9 / 10, qPrintable(QStringLiteral("%1 of %2").arg(best).arg(bottom - top)));
    // Nothing of it in the gap between the columns.
    QVERIFY(!hasInk(page, QRect(qRound(right * 2) + 4, top, 24, bottom - top)));
}

// Raw HTML with many links that never close: finding the links (each one a
// search to the end of the block) stays linear. The links found are the ones
// the pattern used before found.
void TestPrinting::linkAddressesOfUnclosedLinks()
{
    // The pattern as it was.
    const auto before = [](const QString &html) {
        if (!html.contains(QLatin1String("<a ")))
            return html;
        static const QRegularExpression link(QStringLiteral("<a\\s[^>]*?href=\"([^\"]*)\"[^>]*>(.*?)</a>"),
                                             QRegularExpression::DotMatchesEverythingOption);
        static const QRegularExpression scheme(QStringLiteral("^(?:[a-zA-Z][a-zA-Z0-9+.-]*://|mailto:)"));
        QString out;
        qsizetype at = 0;
        for (auto it = link.globalMatch(html); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            out += QStringView(html).mid(at, m.capturedEnd() - at);
            at = m.capturedEnd();
            const QString href = vn::plainTextOfHtml(m.captured(1)).trimmed();
            if (href.isEmpty() || href.startsWith(u'#'))
                continue;
            const QString text = vn::plainTextOfHtml(m.captured(2)).trimmed();
            const QString shown = QUrl::fromPercentEncoding(href.toUtf8());
            QString bare = shown;
            bare.remove(scheme);
            if (!text.isEmpty() && (text == href || text == shown || text == bare))
                continue;
            out += QStringLiteral(" (") + shown.toHtmlEscaped() + u')';
        }
        out += QStringView(html).mid(at);
        return out;
    };
    static const char *const pieces[] = {"<a ", "<a\thref=\"", "<a\nclass=\"x\" href=\"", "href=\"", "\"", ">", "</a>",
                                         "x", "<a href=\"#a\">", "https://e.com/", " ", "<b>", "<a", "</a", "y>z", "'",
                                         "<A href=\"u\">", "<a href=\"v\">v</a>", "<a href=\"w\" title=\"t>\">"};
    QRandomGenerator random(7);
    int withAddresses = 0;
    for (int i = 0; i < 4000; ++i) {
        QString html;
        const int count = 1 + int(random.bounded(14));
        for (int k = 0; k < count; ++k)
            html += QString::fromUtf8(pieces[random.bounded(int(std::size(pieces)))]);
        const QString expected = before(html);
        QCOMPARE(MarkdownSource::withLinkAddresses(html), expected);
        withAddresses += expected != html;
    }
    QVERIFY2(withAddresses > 200, qPrintable(QString::number(withAddresses)));

    QString html = QStringLiteral("<p>");
    for (int i = 0; i < 10000; ++i)
        html += QStringLiteral("<a href=\"https://example.com/%1\">link ").arg(i);
    html += QStringLiteral("</p>");
    ThreadCpuTimer timer;
    QCOMPARE(MarkdownSource::withLinkAddresses(html), html);
    QVERIFY2(timer.elapsed() < 200, qPrintable(QString::number(timer.elapsed())));
}

void TestPrinting::markdownLinkAddresses()
{
    QCOMPARE(MarkdownSource::withLinkAddresses(QStringLiteral("<p>See <a href=\"https://example.com/a?b=1&amp;c=2\">the notes</a>.</p>")),
             QStringLiteral("<p>See <a href=\"https://example.com/a?b=1&amp;c=2\">the notes</a> (https://example.com/a?b=1&amp;c=2).</p>"));
    // Not for an autolink, a link to a place in the document, a mail link written as the address.
    for (const char *html : {"<p><a href=\"https://example.com\">https://example.com</a></p>",
                             "<p><a href=\"http://www.example.com\">www.example.com</a></p>",
                             "<p><a href=\"#setup\">Setup</a></p>",
                             "<p><a href=\"mailto:me@example.com\">me@example.com</a></p>"}) {
        const QString source = QString::fromUtf8(html);
        QCOMPARE(MarkdownSource::withLinkAddresses(source), source);
    }
    // Percent-encoded addresses read as written.
    QCOMPARE(MarkdownSource::withLinkAddresses(QStringLiteral("<a href=\"notes/caf%C3%A9.md\">Café</a>")),
             QStringLiteral("<a href=\"notes/caf%C3%A9.md\">Café</a> (notes/café.md)"));

    // On paper: the line with the link is longer with its address.
    const QString text = QStringLiteral("See [the notes](https://example.com/a/very/long/address/for/the/notes) here.\n");
    MarkdownSource off(text, markdownOptions());
    MarkdownSource::Options options = markdownOptions();
    options.linkAddresses = true;
    MarkdownSource on(text, options);
    const PageSetup setup = letter();
    off.paginate(setup.contentRect().size());
    on.paginate(setup.contentRect().size());
    const QImage a = renderPage(setup, DocumentInfo(), off, 0, 612);
    const QImage b = renderPage(setup, DocumentInfo(), on, 0, 612);
    // The first line, from the middle of the page on: ink only with the address.
    const QRect right(320, 72, 540 - 320, 20);
    QVERIFY(!hasInk(a, right));
    QVERIFY(hasInk(b, right));
}

void TestPrinting::markdownTextSize()
{
    QList<int> counts;
    for (const int percent : {90, 100, 110}) {
        MarkdownSource::Options options = markdownOptions();
        options.sizes.body = TextSizes::visualBody() * percent / 100;
        MarkdownSource source(sections(40), options);
        source.paginate(letter().contentRect().size());
        counts.append(source.pageCount());
    }
    QVERIFY2(counts[0] < counts[1] && counts[1] < counts[2],
             qPrintable(QStringLiteral("%1 %2 %3").arg(counts[0]).arg(counts[1]).arg(counts[2])));
}

void TestPrinting::markdownDarkColorsPrintOnWhite()
{
    Settings &settings = Settings::instance();
    const QString themeId = theme::currentThemeId();
    const QList<std::pair<QString, QColor>> dark = {{QStringLiteral("editor"), QColor(0x101010)},
                                                    {QStringLiteral("text"), QColor(0xF0F0F0)},
                                                    {QStringLiteral("codeBlock"), QColor(0x303030)},
                                                    {QStringLiteral("accent"), QColor(0x80C0FF)}};
    for (const auto &[role, color] : dark)
        settings.setColorOverride(themeId, role, color);
    QCOMPARE(theme::color(theme::Role::text), QColor(0xF0F0F0));
    const QString text = QStringLiteral("# Dark theme\n\n") + paragraph(1, 120)
                         + QStringLiteral("\n\n```cpp\nint main() { return 0; }\n```\n");
    MarkdownSource source(text, markdownOptions());
    const PageSetup setup = letter();
    source.paginate(setup.contentRect().size());
    const QImage page = renderPage(setup, DocumentInfo(), source, 0, 612);
    // The text: dark ink on a light page.
    const auto [darkest, mean] = greys(page, QRect(72, 72, 468, 120));
    QVERIFY2(darkest < 80, qPrintable(QString::number(darkest)));
    QVERIFY2(mean > 200, qPrintable(QString::number(mean)));
    // The code box is light grey, as in the default theme.
    const QList<MarkdownSource::Placed> placed = source.pageContents(0);
    const MarkdownSource::Placed code = placed.constLast();
    const QPoint inBox(72 + 2, qRound(72 + code.top + code.height / 2));
    QVERIFY2(qGray(page.pixel(inBox)) > 220, qPrintable(QString::number(qGray(page.pixel(inBox)))));
    // The app keeps its colours.
    QCOMPARE(theme::color(theme::Role::text), QColor(0xF0F0F0));
    for (const auto &[role, color] : dark)
        settings.resetColorOverride(themeId, role);
}

void TestPrinting::markdownWindow()
{
    PrintDocument document;
    document.text = QStringLiteral("Intro line.\n\n# Notes on *feasibility*\n\nText.\n");
    document.info.name = QStringLiteral("notes.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    QVERIFY(dynamic_cast<const MarkdownSource *>(&dialog->source()));
    // The header: the document's title by default.
    auto *header = dialog->findChild<QComboBox *>(QStringLiteral("header"));
    QCOMPARE(header->currentData().toString(), QStringLiteral("documentTitle"));
    QCOMPARE(dialog->pageSetup().header, Header::DocumentTitle);
    QCOMPARE(dialog->source().documentTitle(), QStringLiteral("Notes on feasibility"));
    DocumentInfo info = document.info;
    info.title = dialog->source().documentTitle();
    QCOMPARE(headerText(Header::DocumentTitle, info).left, QStringLiteral("Notes on feasibility"));
    // The Markdown section instead of the Text one.
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QVERIFY(dialog->findChild<QWidget *>(QStringLiteral("markdownSection"))->isVisible());
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("textSection"))->isVisible());

    // The choices are remembered, the header apart from text files'.
    dialog->findChild<QComboBox *>(QStringLiteral("columns"))->setCurrentIndex(1);
    auto *links = dialog->findChild<QComboBox *>(QStringLiteral("linkAddresses"));
    links->setCurrentIndex(links->findData(QStringLiteral("after")));
    auto *size = dialog->findChild<QComboBox *>(QStringLiteral("bodySize"));
    size->setCurrentIndex(size->findData(12.0));
    header->setCurrentIndex(header->findData(QStringLiteral("fileName")));
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("notes.pdf"))));
    QCOMPARE(Settings::instance().number(key::printColumns), 2);
    QVERIFY(Settings::instance().flag(key::printLinkAddresses));
    QVERIFY(Settings::instance().text(key::printMore).contains(QLatin1String("\"body\":12")));
    QCOMPARE(Settings::instance().text(key::printMarkdownHeader), QStringLiteral("fileName"));
    QCOMPARE(Settings::instance().text(key::printHeader), QStringLiteral("fileNameAndDate"));
    dialog.reset();
    dialog.reset(openDialog(document));
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("columns"))->currentData().toInt(), 2);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("bodySize"))->currentData().toDouble(), 12.0);
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown);
    QCOMPARE(markdown->options().columns, 2);
    QVERIFY(markdown->options().linkAddresses);
    dialog.reset();

    // A text file has no Markdown section nor title.
    document.markdown = false;
    dialog.reset(openDialog(document));
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("markdownSection")));
    header = dialog->findChild<QComboBox *>(QStringLiteral("header"));
    QCOMPARE(header->findData(QStringLiteral("documentTitle")), -1);
    dialog.reset();
}

void TestPrinting::markdownSourceText()
{
    PrintDocument document;
    document.text = QStringLiteral("# Title\n\nSome *text*.\n");
    document.info.name = QStringLiteral("notes.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    auto *mode = dialog->findChild<QComboBox *>(QStringLiteral("markdownMode"));
    mode->setCurrentIndex(mode->findData(QStringLiteral("source")));
    // Step 1's text, and its section back.
    const auto *text = dynamic_cast<const PlainTextSource *>(&dialog->source());
    QVERIFY(text);
    QCOMPARE(text->pageText(0).first(), QStringLiteral("# Title"));
    QVERIFY(dialog->findChild<QWidget *>(QStringLiteral("textSection"))->isVisible());
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("columns"))->isVisible());
    // The title stays a header choice.
    QCOMPARE(dialog->pageSetup().header, Header::DocumentTitle);
    mode->setCurrentIndex(mode->findData(QStringLiteral("visual")));
    QVERIFY(dynamic_cast<const MarkdownSource *>(&dialog->source()));
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("textSection"))->isVisible());
    dialog.reset();
}

void TestPrinting::markdownPdf()
{
    PrintDocument document;
    document.text = sections(30) + table(40);
    document.info.name = QStringLiteral("long.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    // The count once all is laid out (the window lays out the rest between
    // its events: on a slow machine only some pages are ready at first).
    QTRY_VERIFY_WITH_TIMEOUT(dialog->source().isComplete(), 60000);
    const int total = dialog->source().pageCount();
    QVERIFY(total > 2);
    const QString file = m_dir.filePath(QStringLiteral("long.pdf"));
    QString error;
    QVERIFY2(dialog->writePdf(file, &error), qPrintable(error));
    QCOMPARE(pdfPageCount(file), total);
    // Two columns: fewer or as many pages, and the PDF follows.
    auto *columns = dialog->findChild<QComboBox *>(QStringLiteral("columns"));
    columns->setCurrentIndex(columns->findData(2));
    const QString two = m_dir.filePath(QStringLiteral("long-two.pdf"));
    QVERIFY(dialog->writePdf(two));
    QTRY_VERIFY_WITH_TIMEOUT(dialog->source().isComplete(), 60000);
    QCOMPARE(pdfPageCount(two), dialog->source().pageCount());
    QVERIFY(dialog->source().pageCount() <= total);
    dialog.reset();

    // A diagram is drawn on another thread: saving waits for it.
    document.text = QStringLiteral("# Flow\n\n```mermaid\nflowchart LR\n  Print-->Paper\n```\n");
    dialog.reset(openDialog(document));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown);
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("flow.pdf"))));
    QVERIFY(!markdown->isPending());
    const QList<MarkdownSource::Placed> placed = markdown->pageContents(0);
    QCOMPARE(placed.constLast().kind, md::RowKind::Picture);
    dialog.reset();
}

// LaTeX's \begin{algorithm} is saved as the typeset algorithm in a code block
// only; straight in the text it is plain text, as in other editors.
void TestPrinting::latexAlgorithmPdf()
{
    const QString algorithm = QStringLiteral(
        "\\begin{algorithm}[H]\n\\SetKwInOut{Input}{Input}\n\\Input{A list $a_1, \\dots, a_n$}\n\n"
        "\\While{While condition}{\n    instructions\\;\n    \\eIf{$x > 0$}{\n        instructions1\\;\n    }{\n"
        "        instructions2\\;\n    }\n}\n\\caption{While loop with If/Else condition}\n\\end{algorithm}\n");
    const QString before = QStringLiteral("---\nheader-includes:\n  - \\usepackage{algorithm2e}\n---\n# Sample\n\nText\n\n");
    QList<QImage> pages;
    for (const bool fence : {false, true}) {
        PrintDocument document;
        document.text = before + (fence ? QStringLiteral("```algorithm\n") + algorithm + QStringLiteral("```\n") : algorithm)
                        + QStringLiteral("\nAfter\n");
        document.info.name = QStringLiteral("algorithm.md");
        document.markdown = true;
        TestDialog dialog(openDialog(document));
        const QString file = m_dir.filePath(fence ? QStringLiteral("fenced.pdf") : QStringLiteral("latex.pdf"));
        QString error;
        QVERIFY2(dialog->writePdf(file, &error), qPrintable(error)); // (Waits for the formulas.)
        QCOMPARE(pdfPageCount(file), 1);
        if (const QString keep = qEnvironmentVariable("VN_SCREENSHOT_DIR"); !keep.isEmpty())
            QFile::copy(file, keep + u'/' + QFileInfo(file).fileName());
        const auto &source = dynamic_cast<const MarkdownSource &>(dialog->source());
        QVERIFY(!source.isPending());
        QImage page(700, 900, QImage::Format_RGB32);
        page.fill(Qt::white);
        QPainter painter(&page);
        source.paintPage(painter, 0);
        painter.end();
        pages.append(page);
    }
    QVERIFY(pages.at(0) != pages.at(1));
    // The plain one is the page of the same text with nothing of LaTeX to
    // see: its backslashes escaped.
    PrintDocument escaped;
    escaped.text = before + QString(algorithm).replace(QLatin1String("\\begin"), QLatin1String("\\\\begin")) + QStringLiteral("\nAfter\n");
    escaped.info.name = QStringLiteral("algorithm.md");
    escaped.markdown = true;
    TestDialog dialog(openDialog(escaped));
    QString error;
    QVERIFY2(dialog->writePdf(m_dir.filePath(QStringLiteral("escaped.pdf")), &error), qPrintable(error));
    QImage page(700, 900, QImage::Format_RGB32);
    page.fill(Qt::white);
    QPainter painter(&page);
    dynamic_cast<const MarkdownSource &>(dialog->source()).paintPage(painter, 0);
    painter.end();
    QCOMPARE(pages.at(0), page);
}

// An algorithm printed as a selection looks as the document's front matter,
// not in the selection, has it: with vlined, no end line.
void TestPrinting::selectedAlgorithmKeepsItsStyle()
{
    const QString algorithm = QStringLiteral("```algorithm\n\\begin{algorithm}\n\\If{a}{b\\;}\n\\end{algorithm}\n```\n");
    PrintDocument document;
    document.text = QStringLiteral("---\na: \\usepackage[vlined]{algorithm2e}\n---\n\nText\n\n") + algorithm;
    document.info.name = QStringLiteral("algorithm.md");
    document.markdown = true;
    document.selectionStart = int(document.text.indexOf(algorithm));
    document.selectionEnd = int(document.text.size());
    TestDialog dialog(openDialog(document));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Selection)));
    const auto *source = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(source);
    QTRY_VERIFY_WITH_TIMEOUT(source->isComplete() && source->pageCount() == 1, 30000);
    const auto ink = [](const MarkdownSource &s) {
        QImage page(700, 900, QImage::Format_RGB32);
        page.fill(Qt::white);
        QPainter painter(&page);
        s.paintPage(painter, 0);
        return page;
    };
    // As the same algorithm with the setting in it.
    MarkdownSource::Options options = source->options();
    options.algorithmStyle = 0;
    MarkdownSource own(QString(algorithm).replace(QLatin1String("\\If"), QLatin1String("\\SetAlgoVlined\\If")), options);
    own.paginate(QSizeF(500, 700));
    MarkdownSource selected(algorithm, source->options());
    selected.paginate(QSizeF(500, 700));
    QCOMPARE(ink(selected), ink(own));
    MarkdownSource plain(algorithm, options);
    plain.paginate(QSizeF(500, 700));
    QVERIFY(ink(selected) != ink(plain));
}

void TestPrinting::markdownCurrentPage()
{
    PrintDocument document;
    document.text = sections(40);
    document.info.name = QStringLiteral("long.md");
    document.markdown = true;
    const int line = int(document.text.left(document.text.indexOf(QStringLiteral("## Section 33"))).count(u'\n'));
    document.caretPosition = int(document.text.indexOf(QStringLiteral("p330w18")));
    TestDialog dialog(openDialog(document));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::CurrentPage)));
    const auto &source = dynamic_cast<const MarkdownSource &>(dialog->source());
    // (The window lays out for a set time before it shows, the rest after:
    // on a busy machine the caret's page may not be laid out yet.)
    QTRY_VERIFY_WITH_TIMEOUT(source.isComplete(), 30000);
    const int page = source.pageAt(document.caretPosition);
    QVERIFY(page > 0);
    QCOMPARE(dialog->pagesToPrint(), QList<int>({page}));
    // The page shows the paragraph the caret is in.
    const QList<MarkdownSource::Placed> placed = source.pageContents(page);
    const int caretLine = int(document.text.left(document.caretPosition).count(u'\n'));
    QVERIFY(std::any_of(placed.begin(), placed.end(),
                        [caretLine](const auto &p) { return p.firstLine <= caretLine && caretLine <= p.lastLine; }));
    // A heading's page is the page it is on; the start is the first page.
    const int headingPage = source.pageAt(int(document.text.indexOf(QStringLiteral("## Section 33"))));
    const QList<MarkdownSource::Placed> there = source.pageContents(headingPage);
    QVERIFY(std::any_of(there.begin(), there.end(), [line](const auto &p) { return p.firstLine == line; }));
    QCOMPARE(source.pageAt(0), 0);
    QCOMPARE(source.pageAt(int(document.text.size())), source.pageCount() - 1);
    dialog.reset();
}

// A book-length file: where each part of a row went (for pageAt) is kept
// in document order without going over all the parts before again for each
// page, which slowed the layout down page by page.
void TestPrinting::longDocumentKeepsOrderOnce()
{
    const int blocks = qEnvironmentVariableIntValue("VN_BOOK_BLOCKS") > 0 ? qEnvironmentVariableIntValue("VN_BOOK_BLOCKS") : 3000;
    QString text;
    for (int i = 0; i < blocks; ++i) {
        if (i % 50 == 0)
            text += QStringLiteral("## Chapter %1\n\n").arg(i / 50);
        text += paragraph(i, 30) + QStringLiteral("\n\n");
    }
    QElapsedTimer timer;
    timer.start();
    MarkdownSource source(text, markdownOptions());
    source.paginate(letter().contentRect().size());
    qInfo("%d blocks, %d pages: laid out %lld ms, %lld parts ordered", blocks, source.pageCount(), timer.elapsed(),
          qlonglong(source.spotSteps()));
    QVERIFY(source.pageCount() > 100);
    // Each part is put in order about once, not once for each page after it.
    QVERIFY2(source.spotSteps() < 4 * blocks, qPrintable(QString::number(source.spotSteps())));
    QCOMPARE(source.pageAt(0), 0);
    QCOMPARE(source.pageAt(int(text.indexOf(QStringLiteral("p%1w0").arg(blocks - 1)))), source.pageCount() - 1);
    // Every paragraph's page, as the pages show it.
    for (int page = 0; page < source.pageCount(); page += 7) {
        for (const MarkdownSource::Placed &p : source.pageContents(page)) {
            if (!p.whole)
                continue;
            qsizetype at = 0;
            for (int line = 0; line < p.firstLine; ++line)
                at = text.indexOf(u'\n', at) + 1;
            QCOMPARE(source.pageAt(int(at)), page);
        }
    }
}

void TestPrinting::markdownLargeIsFast()
{
    // 2,000 blocks: headings, paragraphs with inline math, lists, code, tables, equations.
    QString text;
    for (int i = 0; i < 400; ++i) {
        text += QStringLiteral("## Part %1\n\n").arg(i);
        text += paragraph(i, 40) + QStringLiteral(" with $x_%1^2 + y$ inline.\n\n").arg(i);
        text += QStringLiteral("- one %1\n- two\n- three\n\n").arg(i);
        if (i % 2)
            text += QStringLiteral("```cpp\nint f%1(int x) {\n    return x * %1;\n}\n```\n\n").arg(i);
        else
            text += table(4) + u'\n';
        text += i % 5 == 0 ? QStringLiteral("$$\n\\sum_{k=1}^{%1} k = \\frac{n(n+1)}{2}\n$$\n\n").arg(i)
                           : paragraph(i + 1000, 25) + QStringLiteral("\n\n");
    }
    ThreadCpuTimer timer; // (This thread's processor time: a busy machine does not stretch it.)
    MarkdownSource source(text, markdownOptions());
    source.paginate(letter().contentRect().size());
    const qint64 laidOut = timer.restart();
    QVERIFY(source.pageCount() > 100);
    const QImage page = renderPage(letter(), DocumentInfo(), source, source.pageCount() / 2, 800);
    const qint64 rendered = timer.restart();
    // The header or footer changed: the same pages, at once.
    source.paginate(letter().contentRect().size());
    const qint64 again = timer.restart();

    PrintDocument document;
    document.text = text;
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    const qint64 opened = timer.restart();
    dialog->findChild<QComboBox *>(QStringLiteral("footer"))->setCurrentIndex(1);
    const qint64 footer = timer.restart();
    dialog.reset();
    qInfo("2,000 blocks, %d pages: laid out %lld ms, a page %lld ms, again %lld ms, window %lld ms, new footer %lld ms",
          source.pageCount(), laidOut, rendered, again, opened, footer);
    // Generous for a Debug build on a slow machine (the first layout also
    // loads the math fonts); about a third of it here.
    QVERIFY2(laidOut < 5000, qPrintable(QString::number(laidOut)));
    QVERIFY2(opened < 3000, qPrintable(QString::number(opened)));
    QVERIFY2(rendered < 1000, qPrintable(QString::number(rendered)));
    QVERIFY2(again < 50, qPrintable(QString::number(again)));
    QVERIFY2(footer < 200, qPrintable(QString::number(footer)));
    QVERIFY(!page.isNull());
}

void TestPrinting::markdownScreenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("Set VN_SCREENSHOT_DIR to save the Print window and pages of a Markdown file.");
    QVERIFY(QDir().mkpath(dir));
    QTemporaryDir files;
    makePicture(files.path(), 800, 450);
    PrintDocument document;
    document.text = QStringLiteral(
        "# Notes on feasibility\n\n"
        "When the problem is feasible, set $k^*(x) = K + 1$ and keep going. Otherwise the bound "
        "$\\lambda_{\\min}(A) > 0$ fails and the search stops at the last good $k$.\n\n"
        "## Setup\n\n"
        "Every instance has $n$ items with weights $a_i$, and one budget $b$. A choice $x \\in \\{0,1\\}^n$ "
        "is feasible when\n\n"
        "$$\n\\sum_{i=1}^{n} a_i x_i \\le b.\n$$\n\n"
        "- Items are sorted by $a_i / c_i$ first.\n- Ties keep the input order.\n"
        "- The budget is checked once per round.\n\n"
        "## Results\n\n") + paragraph(1, 180) + QStringLiteral("\n\n") + table(26) + QStringLiteral(
        "\nThe [solver notes](https://example.com/solver/notes) have the full tables. Greedy is fast but "
        "leaves a gap; the exact methods close it at a cost.\n\n"
        "```python\ndef feasible(a, x, b):\n    return sum(ai * xi for ai, xi in zip(a, x)) <= b  "
        "# a long line, wrapped on paper rather than cut off at the margin\n```\n\n"
        "## Discussion\n\n"
        "![The search space](picture.png)\n\n"
        "The dynamic program grows with $b$, so large budgets favour branch and bound. Both find the same "
        "optimum on every instance here, which is a useful check on each.\n\n") + paragraph(2, 120)
        + QStringLiteral("\n");
    document.info.name = QStringLiteral("notes.md");
    document.info.path = QDir(files.path()).filePath(QStringLiteral("notes.md"));
    document.info.date = QDate::currentDate();
    document.markdown = true;
    for (const int columns : {1, 2}) {
        Settings::instance().setValue(key::printColumns, columns);
        Settings::instance().setValue(key::printLinkAddresses, columns == 2);
        TestDialog dialog(openDialog(document));
        dialog->show();
        QVERIFY(QTest::qWaitForWindowExposed(dialog));
        QTest::qWait(100);
        const QString name = columns == 1 ? QStringLiteral("one") : QStringLiteral("two");
        QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-md-%1-window.png").arg(name)));
        // The pages at 150 dpi.
        for (int page = 0; page < dialog->source().pageCount(); ++page) {
            const QImage image = renderPage(dialog->pageSetup(), document.info, dialog->source(), page,
                                            qRound(dialog->pageSetup().paperSize().width() * 150 / 72));
            QVERIFY(image.save(dir + QStringLiteral("/print-md-%1-page%2.png").arg(name).arg(page + 1)));
        }
        QVERIFY(dialog->writePdf(dir + QStringLiteral("/print-md-%1.pdf").arg(name)));
        dialog.reset();
    }
}

// Review fixes -----------------------------------------------------------------

void TestPrinting::waitKeepsWindowSafe()
{
    // Saving waits for diagrams in a loop of its own: the window may be
    // closed (Esc, Cancel, its close button) or its buttons pressed meanwhile.
    // Closing it stops the wait and closes it once saving has returned (not
    // inside the wait: it is deleted on close); nothing else can be pressed.
    PrintDocument document;
    document.text = QStringLiteral("# Flow\n\n") + freshDiagram();
    document.info.name = QStringLiteral("flow.md");
    document.markdown = true;
    for (const int how : {0, 1, 2}) {
        document.text = QStringLiteral("# Flow\n\n") + freshDiagram();
        TestDialog dialog(openDialog(document));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        // (Shown without waiting: the diagram would come in meanwhile.)
        dialog->show();
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
        QVERIFY(markdown && markdown->isPending());
        auto *pdf = dialog->findChild<QPushButton *>(QStringLiteral("pdf"));
        auto *next = dialog->findChild<QPushButton *>(QStringLiteral("next"));
        bool tried = false;
        bool buttonsEnabled = true;
        QTimer::singleShot(0, dialog, [&] {
            tried = true;
            buttonsEnabled = pdf->isEnabled() || next->isEnabled();
            if (how == 0)
                QTest::keyClick(dialog, Qt::Key_Escape);
            else if (how == 1)
                dialog->reject();
            else
                dialog->close();
        });
        const QString file = m_dir.filePath(QStringLiteral("wait.pdf"));
        QFile::remove(file);
        QVERIFY(!dialog->writePdf(file));
        QVERIFY(tried);
        QVERIFY2(dialog, "the window was deleted while saving");
        QVERIFY(!buttonsEnabled);
        QVERIFY(!QFile::exists(file));
        QTRY_VERIFY2(!dialog, qPrintable(QString::number(how)));
    }
    // Not closed: it saves once the diagram is in.
    document.text = QStringLiteral("# Flow\n\n") + freshDiagram();
    TestDialog dialog(openDialog(document));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    auto *pdf = dialog->findChild<QPushButton *>(QStringLiteral("pdf"));
    auto *next = dialog->findChild<QPushButton *>(QStringLiteral("next"));
    const QString file = m_dir.filePath(QStringLiteral("wait.pdf"));
    QVERIFY(dialog->writePdf(file));
    QVERIFY(dialog->isVisible());
    QVERIFY(!markdown->isPending());
    QCOMPARE(pdfPageCount(file), 1);
    // Usable again afterwards.
    QVERIFY(pdf->isEnabled());
    QVERIFY(next->isEnabled());
    dialog->reject();
    QTRY_VERIFY(!dialog);
}

void TestPrinting::selectionDiagramsWaitedForSystemPrint()
{
    // The system window chose Selection (and landscape): the selection's
    // pages are laid out only now, and their diagram is waited for.
    PrintDocument document;
    const QString diagram = freshDiagram();
    document.text = QStringLiteral("# Flow\n\nIntro.\n\n") + diagram + QStringLiteral("\nAfter.\n");
    document.selectionStart = int(document.text.indexOf(QStringLiteral("```")));
    document.selectionEnd = int(document.text.indexOf(QStringLiteral("After.")));
    document.info.name = QStringLiteral("flow.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(m_dir.filePath(QStringLiteral("selection-flow.pdf")));
    printer.setPageSize(QPageSize(QPageSize::Letter));
    printer.setPageOrientation(QPageLayout::Landscape);
    printer.setPrintRange(QPrinter::Selection);
    QVERIFY(dialog->printWithSystemChoices(printer));
    const auto *selection = dynamic_cast<const MarkdownSource *>(dialog->selectionSource());
    QVERIFY(selection);
    QVERIFY(!selection->isPending());
    dialog.reset();
}

void TestPrinting::saveAsPdfAsksBeforeReplacing()
{
    PrintDocument document;
    document.text = numberedLines(10);
    document.info.name = QStringLiteral("report.txt");
    TestDialog dialog(openDialog(document));
    const QString existing = m_dir.filePath(QStringLiteral("report.pdf"));
    {
        QFile file(existing);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("old report");
    }
    // "report" typed: report.pdf exists, which the file window never saw.
    QString asked;
    answerNextBox(dialog, QMessageBox::No, &asked);
    QVERIFY(!dialog->saveAsPdfTo(m_dir.filePath(QStringLiteral("report"))));
    QCOMPARE(fileBytes(existing), QByteArray("old report"));
    QVERIFY2(asked.contains(QStringLiteral("report.pdf")), qPrintable(asked));
    // Yes replaces it.
    answerNextBox(dialog, QMessageBox::Yes);
    QVERIFY(dialog->saveAsPdfTo(m_dir.filePath(QStringLiteral("report"))));
    QCOMPARE(pdfPageCount(existing), 1);
    // A name with its suffix was confirmed by the file window: not asked again.
    QVERIFY(dialog->saveAsPdfTo(existing));
    dialog.reset();
}

void TestPrinting::failedPdfKeepsOldFile()
{
#ifndef Q_OS_LINUX
    QSKIP("Uses /dev/full and a file size limit (Linux).");
#else
    PrintDocument document;
    document.text = numberedLines(400);
    document.info.name = QStringLiteral("big.txt");
    TestDialog dialog(openDialog(document));
    // A device that takes nothing: the failure is reported.
    if (QFileInfo::exists(QStringLiteral("/dev/full"))) {
        QString error;
        QVERIFY(!dialog->writePdf(QStringLiteral("/dev/full"), &error));
        QVERIFY(!error.isEmpty());
    }
    // A disk that fills up halfway: the old file is kept as it was.
    const QString existing = m_dir.filePath(QStringLiteral("big.pdf"));
    const QByteArray old(3000, 'x');
    {
        QFile file(existing);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(old);
    }
    rlimit saved {};
    QCOMPARE(getrlimit(RLIMIT_FSIZE, &saved), 0);
    const auto oldHandler = std::signal(SIGXFSZ, SIG_IGN);
    rlimit small = saved;
    small.rlim_cur = 8192;
    QCOMPARE(setrlimit(RLIMIT_FSIZE, &small), 0);
    QString error;
    const bool written = dialog->writePdf(existing, &error);
    setrlimit(RLIMIT_FSIZE, &saved);
    std::signal(SIGXFSZ, oldHandler);
    QVERIFY(!written);
    QVERIFY(!error.isEmpty());
    QCOMPARE(fileBytes(existing), old);
    // No stray temporary file is left beside it.
    QCOMPARE(QDir(m_dir.path()).entryList({QStringLiteral("big*")}, QDir::Files), QStringList{QStringLiteral("big.pdf")});
    dialog.reset();
#endif
}

namespace {

// Prints through printWithSystemChoices as a system window left `printer`,
// to a PDF file; the pages painted, in order.
QList<int> printedPages(PrintDialog *dialog, QPrinter &printer, const QString &file)
{
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(file);
    QSignalSpy spy(dialog, &PrintDialog::pagesPrinted);
    if (!dialog->printWithSystemChoices(printer) || spy.isEmpty())
        return {-1};
    return spy.constLast().constFirst().value<QList<int>>();
}

} // namespace

// As in the Visual view: the space between two blocks is the blocks', not
// the blank lines' between them in the source.
void TestPrinting::blankLinesAddNothingOnPaper()
{
    // The tops of the blocks printed on the first page, in order.
    const auto tops = [](const QString &text) {
        MarkdownSource source(text, markdownOptions());
        source.paginate(letter().contentRect().size());
        QList<qreal> list;
        for (const MarkdownSource::Placed &p : source.pageContents(0)) {
            if (p.kind != md::RowKind::Gap)
                list.append(p.top);
        }
        return list;
    };
    const auto document = [](int around, int between) {
        const QString blank(around, u'\n');
        const QString math = QStringLiteral("$$\nG_t=\\sum_k r_k\n$$\n");
        return QString(around, u'\n') + QStringLiteral("# Title\n") + blank + QStringLiteral("Some text.\n")
               + QString(between, u'\n') + math + QString(between, u'\n') + math + QString(between, u'\n')
               + QStringLiteral("- one\n- two\n") + blank;
    };
    const QList<qreal> one = tops(document(1, 1));
    QCOMPARE(one.size(), 5);
    QCOMPARE(tops(document(0, 1)), one);
    QCOMPARE(tops(document(3, 2)), one);
    QCOMPARE(tops(document(2, 3)), one);
}

void TestPrinting::systemPrintKeepsGappedRange()
{
    PrintDocument document;
    document.text = numberedLines(400);
    TestDialog dialog(openDialog(document));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Custom)));
    dialog->findChild<QLineEdit *>(QStringLiteral("customPages"))->setText(QStringLiteral("1, 4"));
    QCOMPARE(dialog->pagesToPrint(), QList<int>({0, 3}));
    const QString file = m_dir.filePath(QStringLiteral("gapped.pdf"));
    const auto shown = [&](int first, int last, QPageLayout::Orientation orientation) {
        QPrinter printer(QPrinter::HighResolution);
        QPrintDialog system(&printer);
        dialog->prepareSystemPrint(printer, system);
        // As Linux's window gives it back: the first to the last page.
        printer.setPrintRange(QPrinter::PageRange);
        printer.setFromTo(first, last);
        printer.setPageOrientation(orientation);
        return printedPages(dialog, printer, file);
    };
    // The paper turned there: the pages typed here still stand.
    QCOMPARE(shown(1, 4, QPageLayout::Landscape), QList<int>({0, 3}));
    QCOMPARE(shown(1, 4, QPageLayout::Portrait), QList<int>({0, 3}));
    // A range changed there is obeyed.
    QCOMPARE(shown(2, 3, QPageLayout::Landscape), QList<int>({1, 2}));
    dialog.reset();
}

void TestPrinting::systemPrintCurrentPageAfterRelayout()
{
    PrintDocument document;
    document.text = numberedLines(400);
    document.caretPosition = int(document.text.indexOf(QStringLiteral("line 200\n")));
    TestDialog dialog(openDialog(document));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::CurrentPage)));
    const int portraitPage = dialog->pagesToPrint().constFirst();
    // The caret's page in landscape, laid out as the window lays it out.
    PlainTextSource landscape(document.text, dynamic_cast<const PlainTextSource &>(dialog->source()).options());
    PageSetup turned = dialog->pageSetup();
    turned.orientation = QPageLayout::Landscape;
    landscape.paginate(turned.contentRect().size());
    const int landscapePage = landscape.pageAt(document.caretPosition);
    QVERIFY(landscapePage != portraitPage);

    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog system(&printer);
    dialog->prepareSystemPrint(printer, system);
    QCOMPARE(printer.printRange(), QPrinter::PageRange);
    printer.setPageOrientation(QPageLayout::Landscape);
    QCOMPARE(printedPages(dialog, printer, m_dir.filePath(QStringLiteral("current.pdf"))),
             QList<int>({landscapePage}));
    dialog.reset();
}

// Next while the pages are still being laid out: they are all laid out
// first, so the system window gets the whole count and the pages chosen
// (it got the count so far, and no pages, so printed page 1).
void TestPrinting::systemPrintWaitsForLayout()
{
#ifndef Q_OS_LINUX
    QSKIP("Opens the system print window (only Qt's own, on Linux, works offscreen).");
#else
    const QString text = largeMarkdown();
    PrintDocument document;
    document.text = text;
    document.info.name = QStringLiteral("long.md");
    document.markdown = true;
    document.caretPosition = int(text.size()) - 10; // On the last page
    for (const PrintDialog::Range chosen :
         {PrintDialog::Range::CurrentPage, PrintDialog::Range::Custom, PrintDialog::Range::Selection}) {
        // A selection's job: the system window counts the whole document's pages.
        if (chosen == PrintDialog::Range::Selection) {
            document.selectionStart = int(text.size()) / 2;
            document.selectionEnd = int(text.size()) - 5;
        }
        TestDialog dialog(openDialog(document));
        dialog->setSystemWindowGivesSelection(true);
        dialog->show();
        // The whole document laid out at once, for comparison.
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
        QVERIFY(markdown);
        MarkdownSource whole(text, markdown->options());
        whole.paginate(dialog->pageSetup().contentRect().size());
        QVERIFY(whole.pageCount() > 3);
        auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
        range->setCurrentIndex(range->findData(int(chosen)));
        if (chosen == PrintDialog::Range::Custom)
            dialog->findChild<QLineEdit *>(QStringLiteral("customPages"))->setText(QStringLiteral("3"));
        // (Whether it still is depends on the machine; the result must not.)
        qInfo("laid out when Next is pressed: %s", markdown->isComplete() ? "all" : "not all");
        int maxPage = -1;
        QPrinter::PrintRange printRange = QPrinter::AllPages;
        QString ranges = QStringLiteral("(not shown)");
        QTimer watch;
        watch.setInterval(20);
        connect(&watch, &QTimer::timeout, &watch, [&] {
            auto *system = qobject_cast<QPrintDialog *>(QApplication::activeModalWidget());
            if (!system)
                return;
            maxPage = system->maxPage();
            printRange = system->printer()->printRange();
            ranges = system->printer()->pageRanges().toString();
            system->reject();
        });
        watch.start();
        auto *next = dialog->findChild<QAbstractButton *>(QStringLiteral("next"));
        QVERIFY(next);
        QTRY_VERIFY(next->isEnabled());
        next->click();
        watch.stop();
        QCOMPARE(maxPage, whole.pageCount());
        if (chosen == PrintDialog::Range::Selection) {
            QCOMPARE(printRange, QPrinter::Selection);
        } else {
            QCOMPARE(printRange, QPrinter::PageRange);
            const int page = chosen == PrintDialog::Range::CurrentPage ? whole.pageAt(document.caretPosition) + 1 : 3;
            QCOMPARE(ranges, QString::number(page));
        }
        dialog.reset();
    }
#endif
}

void TestPrinting::systemPrintSelectionIsTheJob()
{
    PrintDocument document;
    document.text = numberedLines(400);
    document.selectionStart = int(document.text.indexOf(QStringLiteral("line 100\n")));
    document.selectionEnd = int(document.text.indexOf(QStringLiteral("line 220\n")));
    TestDialog dialog(openDialog(document));
    const int total = dialog->source().pageCount();
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Selection)));
    const int selected = dialog->source().pageCount();
    QVERIFY(selected > 1 && selected < total);
    const auto pagesUpTo = [](int count) {
        QList<int> pages;
        for (int i = 0; i < count; ++i)
            pages.append(i);
        return pages;
    };
    const QString file = m_dir.filePath(QStringLiteral("selection.pdf"));

    // Linux and Windows: the system window has Selection of its own; All
    // and page numbers there are the whole document's.
    dialog->setSystemWindowGivesSelection(true);
    {
        QPrinter printer(QPrinter::HighResolution);
        QPrintDialog system(&printer);
        dialog->prepareSystemPrint(printer, system);
        QCOMPARE(system.maxPage(), total);
        QCOMPARE(printer.printRange(), QPrinter::Selection);
        QCOMPARE(printedPages(dialog, printer, file), pagesUpTo(selected));
        QCOMPARE(pdfPageCount(file), selected);
        printer.setPrintRange(QPrinter::AllPages);
        QCOMPARE(printedPages(dialog, printer, file), pagesUpTo(total));
        QCOMPARE(pdfPageCount(file), total);
        printer.setPrintRange(QPrinter::PageRange);
        printer.setFromTo(total, total);
        QCOMPARE(printedPages(dialog, printer, file), QList<int>({total - 1}));
    }
    // macOS gives All (or a page range) back, never Selection: the job is
    // the selection, and the system window counts its pages.
    dialog->setSystemWindowGivesSelection(false);
    {
        QPrinter printer(QPrinter::HighResolution);
        QPrintDialog system(&printer);
        dialog->prepareSystemPrint(printer, system);
        QCOMPARE(system.maxPage(), selected);
        printer.setPrintRange(QPrinter::AllPages);
        QCOMPARE(printedPages(dialog, printer, file), pagesUpTo(selected));
        QCOMPARE(pdfPageCount(file), selected);
        printer.setPrintRange(QPrinter::PageRange);
        printer.setFromTo(2, 2);
        QCOMPARE(printedPages(dialog, printer, file), QList<int>({1}));
        QCOMPARE(pdfPageCount(file), 1);
    }
    dialog.reset();
}

void TestPrinting::cupsPageChoices()
{
    // Odd pages of 1-4, last page first: pages 3 and 1 (CUPS would pick the
    // odd places of the reversed pages, 4 and 2).
    QStringList options{QStringLiteral("page-set"), QStringLiteral("odd"), QStringLiteral("job-priority"),
                        QStringLiteral("50")};
    const QList<int> odd = applyCupsPageChoices({0, 1, 2, 3}, &options, false);
    QCOMPARE(odd, QList<int>({0, 2}));
    QCOMPARE(printOrder(odd, true, 1, true), QList<int>({2, 0}));
    QCOMPARE(options, QStringList({QStringLiteral("job-priority"), QStringLiteral("50")}));
    // Pages 2-4 chosen, odd: Qt's window stored "even" (it counts from page 2).
    options = QStringList{QStringLiteral("page-set"), QStringLiteral("even")};
    QCOMPARE(applyCupsPageChoices({1, 2, 3}, &options, true), QList<int>({2}));
    QVERIFY(options.isEmpty());
    // Page numbers typed under "Pages" (CUPS's page-ranges), with a gap.
    options = QStringList{QStringLiteral("page-ranges"), QStringLiteral("2-3,5"), QStringLiteral("page-set"),
                          QStringLiteral("all")};
    QCOMPARE(applyCupsPageChoices({0, 1, 2, 3, 4, 5}, &options, false), QList<int>({1, 2, 4}));
    QVERIFY(options.isEmpty());
    // Nothing of theirs: as given.
    options = QStringList{QStringLiteral("job-priority"), QStringLiteral("50")};
    QCOMPARE(applyCupsPageChoices({3, 5}, &options, false), QList<int>({3, 5}));
    QCOMPARE(options.size(), 2);
}

void TestPrinting::systemPrintOrderAndCopies()
{
    PrintDocument document;
    document.text = numberedLines(150);
    TestDialog dialog(openDialog(document));
    QCOMPARE(dialog->source().pageCount(), 3);
    const QString file = m_dir.filePath(QStringLiteral("order.pdf"));
    {
        // Last page first: Qt leaves it to the application (QPrinter::setPageOrder).
        // (Set on a PDF printer: Windows' own print engine keeps no page
        // order, always giving the first page first, and its print window
        // offers none: QWin32PrintEngine::setProperty and property,
        // qprintengine_win.cpp. Switched to PDF after, the printer would
        // take that from it: QPrinterPrivate::changeEngines, qprinter.cpp.)
        QPrinter printer(QPrinter::HighResolution);
        printer.setOutputFormat(QPrinter::PdfFormat);
        printer.setPageOrder(QPrinter::LastPageFirst);
        printer.setPrintRange(QPrinter::AllPages);
        QCOMPARE(printedPages(dialog, printer, file), QList<int>({2, 1, 0}));
    }
    {
        // A PDF file (Linux's "Print to File") makes no copies itself.
        QPrinter printer(QPrinter::HighResolution);
        printer.setOutputFormat(QPrinter::PdfFormat);
        QVERIFY(!printer.supportsMultipleCopies());
        printer.setCopyCount(2);
        printer.setCollateCopies(true);
        printer.setPrintRange(QPrinter::AllPages);
        QCOMPARE(printedPages(dialog, printer, file), QList<int>({0, 1, 2, 0, 1, 2}));
        QCOMPARE(pdfPageCount(file), 6);
        printer.setCollateCopies(false);
        printer.setPageOrder(QPrinter::LastPageFirst);
        QCOMPARE(printedPages(dialog, printer, file), QList<int>({2, 2, 1, 1, 0, 0}));
    }
    dialog.reset();
}

void TestPrinting::currentPageInWrappedLine()
{
    // One long line, wrapped over several pages, with tabs (8 columns each)
    // that push its words further on than their characters' count.
    QString line;
    for (int i = 0; i < 400; ++i)
        line += (i % 3 == 0 ? QStringLiteral("\t\t") : QString()) + QStringLiteral("w%1 ").arg(i);
    const QString text = QStringLiteral("first\n") + line + QStringLiteral("\nlast\n");
    PlainTextSource::Options options = textOptions();
    options.tabSize = 8;
    PlainTextSource source(text, options);
    // Two lines a page.
    source.paginate(QSizeF(300, 2.5 * 10 * 1.2));
    QVERIFY(source.linesPerPage() <= 3);
    QVERIFY(source.pageCount() > 10);
    for (const int word : {5, 100, 222, 399}) {
        const QString marker = QStringLiteral("w%1 ").arg(word);
        const int position = int(text.indexOf(marker));
        int expected = -1;
        for (int page = 0; page < source.pageCount() && expected < 0; ++page) {
            const QStringList lines = source.pageText(page);
            if (std::any_of(lines.begin(), lines.end(), [&](const QString &l) { return l.contains(marker); }))
                expected = page;
        }
        QVERIFY(expected >= 0);
        QCOMPARE(source.pageAt(position), expected);
    }
    QCOMPARE(source.pageAt(0), 0);
    QCOMPARE(source.pageAt(int(text.indexOf(QStringLiteral("last")))), source.pageCount() - 1);
}

void TestPrinting::markdownCurrentPageInParagraph()
{
    // One paragraph over several pages: the caret near its end is on its last page.
    const QString text = QStringLiteral("# Title\n\n") + paragraph(7, 3000) + QStringLiteral("\n\nAfter.\n");
    MarkdownSource source(text, markdownOptions());
    source.paginate(letter().contentRect().size());
    QVERIFY(source.pageCount() > 2);
    const int paragraphLine = 2;
    int lastPage = -1;
    for (int page = 0; page < source.pageCount(); ++page) {
        const QList<MarkdownSource::Placed> placed = source.pageContents(page);
        if (std::any_of(placed.begin(), placed.end(), [&](const auto &p) { return p.firstLine == paragraphLine; }))
            lastPage = page;
    }
    QVERIFY(lastPage > 0);
    const int nearEnd = int(text.indexOf(QStringLiteral("p7w2997")));
    QVERIFY(nearEnd > 0);
    QCOMPARE(source.pageAt(nearEnd), lastPage);
    QCOMPARE(source.pageAt(int(text.indexOf(QStringLiteral("p7w0")))), 0);
}

void TestPrinting::markdownCurrentPageWithLinkAddresses()
{
    // A paragraph of several pages with links: printed with their addresses
    // after them, the caret near its end is still on its last page.
    QString words;
    for (int i = 0; i < 2500; ++i) {
        words += i % 25 == 0 ? QStringLiteral("[link%1](https://example.com/a%20long%20path/%1) ").arg(i)
                             : QStringLiteral("p7w%1 ").arg(i);
    }
    const QString text = QStringLiteral("# Title\n\n") + words + QStringLiteral("\n\nAfter.\n");
    MarkdownSource::Options options = markdownOptions();
    options.linkAddresses = true;
    MarkdownSource source(text, options);
    source.paginate(letter().contentRect().size());
    QVERIFY(source.pageCount() > 3);
    int lastPage = -1;
    for (int page = 0; page < source.pageCount(); ++page) {
        const QList<MarkdownSource::Placed> placed = source.pageContents(page);
        if (std::any_of(placed.begin(), placed.end(), [](const auto &p) { return p.firstLine == 2; }))
            lastPage = page;
    }
    QVERIFY(lastPage > 2);
    QCOMPARE(source.pageAt(int(text.indexOf(QStringLiteral("p7w2498")))), lastPage);
    QCOMPARE(source.pageAt(int(text.indexOf(QStringLiteral("p7w1 ")))), 0);
}

void TestPrinting::typingRangeDoesNotLayOutAgain()
{
    // Typing a custom range, or a new header or footer: the same pages.
    QString text;
    for (int i = 0; i < 10000; ++i)
        text += QStringLiteral("%1 the quick brown fox jumps over the lazy dog; the quick brown fox jumps over it again\n").arg(i);
    PrintDocument document;
    document.text = text;
    TestDialog dialog(openDialog(document));
    const auto &source = dynamic_cast<const PlainTextSource &>(dialog->source());
    const int layouts = source.layoutCount();
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    QElapsedTimer timer;
    timer.start();
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Custom)));
    QTest::keyClicks(dialog->findChild<QLineEdit *>(QStringLiteral("customPages")), QStringLiteral("1-3, 5"));
    dialog->findChild<QComboBox *>(QStringLiteral("footer"))->setCurrentIndex(1);
    dialog->findChild<QComboBox *>(QStringLiteral("header"))->setCurrentIndex(1);
    const qint64 typed = timer.elapsed();
    qInfo("10k lines: a range typed and the header and footer changed in %lld ms", typed);
    QCOMPARE(dialog->pagesToPrint(), QList<int>({0, 1, 2, 4}));
    QCOMPARE(source.layoutCount(), layouts);
    // A real change still lays the lines out again.
    auto *size = dialog->findChild<QComboBox *>(QStringLiteral("fontSize"));
    size->setCurrentIndex(size->findData(12));
    QCOMPARE(source.layoutCount(), layouts + 1);
    dialog.reset();
}

void TestPrinting::footerNameWithPlaceholder()
{
    DocumentInfo info;
    info.name = QStringLiteral("100%2 done %1.txt");
    QCOMPARE(footerText(Footer::FileNameAndPage, info, 3, 9), QStringLiteral("100%2 done %1.txt · Page 3"));
}

void TestPrinting::paperIsRemembered()
{
    PrintDocument document;
    document.text = numberedLines(10);
    TestDialog dialog(new PrintDialog(document));
    // Not set: the printer's, or the locale's.
    const QPageSize expected = defaultPaper();
    QCOMPARE(dialog->pageSetup().paper.id(),
             expected.id() == QPageSize::Custom ? paperForLocale(QLocale::system()).id() : expected.id());
    auto *paper = dialog->findChild<QComboBox *>(QStringLiteral("paper"));
    paper->setCurrentIndex(paper->findData(int(QPageSize::A5)));
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("a5.pdf"))));
    dialog.reset(new PrintDialog(document));
    QCOMPARE(dialog->pageSetup().paper.id(), QPageSize::A5);
    dialog.reset();
}

void TestPrinting::markdownHeightChangeKeepsBlocks()
{
    // A new paper height or top and bottom margins: the blocks stay as they
    // are (only a picture's, which fits the column's height, is made again)
    // and only the breaks move.
    QTemporaryDir dir;
    makePicture(dir.path(), 1200, 900);
    const QString text = sections(80) + QStringLiteral("![A gradient](picture.png)\n\n") + sections(10);
    MarkdownSource::Options options = markdownOptions();
    options.baseDirectory = dir.path();
    MarkdownSource source(text, options);
    const QSizeF size = letter().contentRect().size();
    source.paginate(size);
    const int rendered = source.renderCount();
    const QSizeF shorter(size.width(), size.height() - 144);
    ThreadCpuTimer timer; // (This thread's processor time: a busy machine does not stretch it.)
    source.paginate(shorter);
    const qint64 elapsed = timer.elapsed();
    QCOMPARE(source.renderCount() - rendered, 1);
    qInfo("height change: %lld ms", elapsed);
    QVERIFY2(elapsed < 100, qPrintable(QString::number(elapsed)));
    MarkdownSource fresh(text, options);
    fresh.paginate(shorter);
    QVERIFY(samePages(source, fresh));
    // And back.
    source.paginate(size);
    MarkdownSource back(text, options);
    back.paginate(size);
    QVERIFY(samePages(source, back));
}

void TestPrinting::markdownLinkAddressesRenderOnlyLinks()
{
    // "Show link addresses" makes again only the blocks whose links get one.
    const QString text = sections(40) + QStringLiteral("See [the notes](https://example.com/a/long/address/notes) here.\n\n")
                         + sections(5) + QStringLiteral("An autolink <https://example.org> stays.\n\n") + sections(5);
    MarkdownSource source(text, markdownOptions());
    const QSizeF size = letter().contentRect().size();
    source.paginate(size);
    int rendered = source.renderCount();
    MarkdownSource::Options options = markdownOptions();
    options.linkAddresses = true;
    source.setOptions(options);
    source.paginate(size);
    QCOMPARE(source.renderCount() - rendered, 1);
    MarkdownSource on(text, options);
    on.paginate(size);
    QVERIFY(samePages(source, on));
    rendered = source.renderCount();
    source.setOptions(markdownOptions());
    source.paginate(size);
    QCOMPARE(source.renderCount() - rendered, 1);
    MarkdownSource off(text, markdownOptions());
    off.paginate(size);
    QVERIFY(samePages(source, off));
}

void TestPrinting::markdownWindowLaysOutInSteps()
{
    // A long document: the window shows the first page at once and lays out
    // the rest a part at a time, never holding the window up for long.
    const QString text = largeMarkdown();
    {
        // (Fonts and math loaded beforehand.)
        MarkdownSource warm(text.left(4000), markdownOptions());
        warm.paginate(letter().contentRect().size());
    }
    // All of it laid out at once, on this machine, for comparison.
    ThreadCpuTimer timer; // (This thread's processor time: a busy machine does not stretch it.)
    MarkdownSource all(text, markdownOptions());
    all.paginate(letter().contentRect().size());
    const qint64 allTime = timer.elapsed();
    PrintDocument document;
    document.text = text;
    document.info.name = QStringLiteral("long.md");
    document.markdown = true;
    timer.restart();
    TestDialog dialog(openDialog(document));
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown);
    const QImage first = renderPage(dialog->pageSetup(), document.info, *markdown, 0, 400);
    const qint64 opened = timer.elapsed();
    qInfo("window with its first page: %lld ms, %d blocks made (all at once: %lld ms, %d blocks)", opened,
          markdown->renderCount(), allTime, all.renderCount());
    // Only a part of it was laid out (not all, then shown). The window lays
    // out for a set time before showing, so how many blocks that makes, and
    // how the time compares with laying out all of it, depend on the
    // machine; that the layout isn't finished doesn't.
    QVERIFY(!markdown->isComplete());
    QVERIFY2(markdown->renderCount() < all.renderCount(), qPrintable(QString::number(markdown->renderCount())));
    // ... and not long at all, even on a slow machine (one took 332 ms).
    QVERIFY2(opened < 2000, qPrintable(QString::number(opened)));
    QVERIFY(!markdown->pageContents(0).isEmpty());
    QVERIFY(hasInk(first, QRect(40, 60, 300, 200)));
    auto *status = dialog->findChild<QLabel *>(QStringLiteral("PrintStatus"));
    QVERIFY(status);
    QVERIFY(status->isVisible());
    // (Followed by "Drawing N equations…" while formulas not drawn before
    // are on their way: they are when this test runs by itself.)
    QVERIFY2(status->text().startsWith(QStringLiteral("Laying out pages…")), qPrintable(status->text()));
    auto *label = dialog->findChild<QLabel *>(QStringLiteral("PrintPageLabel"));
    QCOMPARE(label->text(), QStringLiteral("Page 1 of …"));
    // The footer of a page says so too until the count is known.
    QCOMPARE(footerText(Footer::PageOfTotal, document.info, 1, 0), QStringLiteral("Page 1 of …"));

    // Choices answer at once as well, the window never held up long.
    ThreadCpuTimer longest;
    qint64 worst = 0;
    QTimer probe;
    probe.setInterval(0);
    connect(&probe, &QTimer::timeout, &probe, [&] {
        worst = qMax(worst, longest.restart());
    });
    auto *columns = dialog->findChild<QComboBox *>(QStringLiteral("columns"));
    timer.restart();
    columns->setCurrentIndex(1);
    const qint64 changed = timer.elapsed();
    qInfo("two columns: %lld ms", changed);
    QVERIFY2(changed < 300, qPrintable(QString::number(changed)));
    longest.start();
    probe.start();
    QTRY_VERIFY_WITH_TIMEOUT(markdown->isComplete(), 30000);
    probe.stop();
    qInfo("longest wait between events while laying out: %lld ms", worst);
    QVERIFY2(worst < 300, qPrintable(QString::number(worst)));
    QTRY_VERIFY_WITH_TIMEOUT(!markdown->isPending(), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(!status->isVisible(), 30000);
    QCOMPARE(label->text(), QStringLiteral("Page 1 of %1").arg(markdown->pageCount()));
    // The same pages as laid out at once.
    MarkdownSource whole(text, markdown->options());
    whole.paginate(dialog->pageSetup().contentRect().size());
    while (whole.mathDrawing() > 0) {
        math::waitForSettled();
        whole.picturesArrived();
        whole.paginate(dialog->pageSetup().contentRect().size());
    }
    QVERIFY(samePages(*markdown, whole));

    // Saving in the middle of a layout: all of it is laid out first.
    columns->setCurrentIndex(0);
    QVERIFY(!markdown->isComplete());
    QSignalSpy printed(dialog, &PrintDialog::pagesPrinted);
    const QString file = m_dir.filePath(QStringLiteral("long.pdf"));
    QVERIFY(dialog->writePdf(file));
    QVERIFY(markdown->isComplete());
    QCOMPARE(printed.size(), 1);
    QCOMPARE(printed.at(0).at(0).value<QList<int>>().size(), markdown->pageCount());
    QCOMPARE(pdfPageCount(file), markdown->pageCount());
    dialog.reset();
}

void TestPrinting::webPicturesDownloadForPrinting()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    PictureServer server;
    server.delay = 500;
    // A document whose pictures the user agreed to: printing downloads the
    // ones not in yet, and waits for them.
    PrintDocument document;
    document.text = QStringLiteral("# Trip\n\n![Summit](%1)\n\nText.\n").arg(server.url(QStringLiteral("/slow/summit.png")));
    document.info.name = QStringLiteral("trip.md");
    document.markdown = true;
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->show();
    auto *status = dialog->findChild<QLabel *>(QStringLiteral("PrintStatus"));
    QVERIFY(status);
    QTRY_COMPARE(status->text(), QStringLiteral("Downloading 1 picture…"));
    QVERIFY(status->isVisible());
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QCOMPARE(markdown->downloading().size(), 1);
    const QString file = m_dir.filePath(QStringLiteral("trip.pdf"));
    QVERIFY(dialog->writePdf(file));
    QCOMPARE(server.requests, QStringList({QStringLiteral("/slow/summit.png")}));
    QCOMPARE(RemoteImages::instance().state(QUrl(server.url(QStringLiteral("/slow/summit.png")))),
             RemoteImages::State::Loaded);
    QVERIFY(!markdown->isPending());
    QVERIFY(markdown->downloading().isEmpty());
    QTRY_VERIFY(!status->isVisible());
    // The picture is on the page: dark blue under the heading.
    const QImage page = renderPage(dialog->pageSetup(), document.info, *markdown, 0, 612);
    QVERIFY(greys(page, QRect(80, 120, 300, 150)).first < 60);
    dialog.reset();

    // Not agreed to: nothing is downloaded.
    document.text = QStringLiteral("![Other](%1)\n").arg(server.url(QStringLiteral("/slow/other.png")));
    document.remoteImages = false;
    dialog.reset(openDialog(document));
    QVERIFY(dialog->writePdf(file));
    QTest::qWait(100);
    QCOMPARE(server.requests.size(), 1);
    QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("PrintStatus"))->isHidden());
    dialog.reset();
}

// A diagram drawn on a worker while the window shows the pages: the window
// says so, and printing waits for it (it never prints as its source), the
// window's thread working on meanwhile, not drawing it.
void TestPrinting::printingWaitsForDiagrams()
{
    // (Its diagram drawn only once the pool is let go, half a second on.)
    HeldPool held;
    PrintDocument document = markdownDocument(QStringLiteral("# Plan\n\n") + slowDiagram() + QStringLiteral("\nAfter.\n"));
    TestDialog dialog(openDialog(document));
    dialog->show();
    auto *status = dialog->findChild<QLabel *>(QStringLiteral("PrintStatus"));
    QVERIFY(status);
    QTRY_COMPARE(status->text(), QStringLiteral("Drawing 1 diagram…"));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown->isPending());
    // How long this thread worked between two ticks of a 5 ms timer while
    // printing waited, and after the last one until it was done (in its own
    // processor time: on the clock a busy machine can keep it from running
    // whatever it does).
    double longestWork = 0;
    int ticks = 0;
    double cpuAtTick = threadCpuMs();
    QTimer ticker;
    ticker.setInterval(5);
    connect(&ticker, &QTimer::timeout, this, [&] {
        const double cpu = threadCpuMs();
        longestWork = qMax(longestWork, cpu - cpuAtTick);
        cpuAtTick = cpu;
        ++ticks;
    });
    ticker.start();
    QTimer::singleShot(500, dialog, [&] { held.release(); });
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("plan.pdf"))));
    longestWork = qMax(longestWork, threadCpuMs() - cpuAtTick);
    ticker.stop();
    QVERIFY(!markdown->isPending());
    QVERIFY2(ticks >= 5, qPrintable(QString::number(ticks)));
    QVERIFY2(longestWork < 150, qPrintable(QStringLiteral("worked %1 ms between ticks").arg(longestWork)));
    QTRY_VERIFY(!status->isVisible());
    dialog.reset();
}

// A narrow diagram with a paragraph beside it whose picture is still
// downloading: once the diagram is in (the paragraph made again beside it),
// printing waits for the picture, and then prints, not for ever.
void TestPrinting::textBesideADiagramWaitsForItsPicture()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    PictureServer server;
    server.delay = 1500;
    const QString picture = server.url(QStringLiteral("/slow/inline.jpg"));
    PrintDocument document = markdownDocument(freshDiagram().replace(QStringLiteral("flowchart LR"), QStringLiteral("flowchart TB"))
                                              + QStringLiteral("\nA sentence with ![a](%1) in it.\n").arg(picture));
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    // (Given up on, as the window closed, if it waits for ever.)
    QTimer::singleShot(30000, dialog.get(), &QDialog::reject);
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("beside.pdf"))));
    QCOMPARE(RemoteImages::instance().state(QUrl(picture)), RemoteImages::State::Loaded);
    QVERIFY(markdown->items().constFirst().around != TextAround::None);
    QVERIFY(!markdown->isPending());
    QCOMPARE(markdown->diagramsDrawing(), 0);
    QVERIFY(markdown->downloading().isEmpty());
    dialog.reset();
}

// A picture in, its arrival not announced yet (RemoteImages says so a
// little later): printing lays the pages out again for it, rather than
// taking the page still waiting for it as stuck and printing it missing.
// (Announcements held back for the whole wait, so that it always happens.)
void TestPrinting::picturesInAreLaidOutBeforeTheyAreAnnounced()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    PictureServer server;
    server.delay = 500;
    const QString picture = server.url(QStringLiteral("/slow/later.jpg"));
    PrintDocument document = markdownDocument(QStringLiteral("# Trip\n\n![Summit](%1)\n\nText.\n").arg(picture));
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown->isPending());
    {
        const QSignalBlocker quiet(&RemoteImages::instance());
        QTimer::singleShot(30000, dialog.get(), &QDialog::reject);
        QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("later.pdf"))));
    }
    QCOMPARE(RemoteImages::instance().state(QUrl(picture)), RemoteImages::State::Loaded);
    QVERIFY(!markdown->isPending());
    // The picture is on the page: dark blue under the heading.
    const QImage page = renderPage(dialog->pageSetup(), document.info, *markdown, 0, 612);
    QVERIFY(greys(page, QRect(80, 120, 300, 150)).first < 60);
    dialog.reset();
}

// A picture that never comes, printed without: printing still waits for the
// diagram (drawn only after the answer), which prints drawn, not as source.
void TestPrinting::printWithoutPicturesStillWaitsForDiagrams()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    PictureServer server;
    HeldPool held;
    PrintDocument document =
        markdownDocument(QStringLiteral("![Missing](%1)\n\n").arg(server.url(QStringLiteral("/hang/missing.jpg"))) + freshDiagram());
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->setDownloadWait(0);
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    int asked = 0;
    int drawing = -1;
    bool without = false;
    answerBoxes(dialog.get(), [&](QMessageBox *box) {
        ++asked;
        drawing = markdown->diagramsDrawing();
        without = printWithout(box);
        QTimer::singleShot(300, dialog, [&] { held.release(); });
        return false;
    });
    const bool written = dialog->writePdf(m_dir.filePath(QStringLiteral("without.pdf")));
    QVERIFY(without);
    QVERIFY(written);
    QCOMPARE(asked, 1);
    QCOMPARE(drawing, 1);
    QCOMPARE(markdown->diagramsDrawing(), 0);
    QCOMPARE(markdown->downloading().size(), 1);
    dialog.reset();
}

// Pages let go of their blocks (a long document's) and the diagrams' cache
// lost their drawings: the diagrams are drawn again on a worker, and the
// pages print once they are in, not without them; the preview, which shows
// them as their source meanwhile, is drawn again when they come.
void TestPrinting::printingWaitsForDiagramsDrawnAgain()
{
    MarkdownSource::setBlockLimit(1);
    const auto reset = qScopeGuard([] { MarkdownSource::setBlockLimit(-1); });
    QString text;
    for (int i = 0; i < 6; ++i)
        text += freshDiagram() + u'\n' + paragraph(i, 120) + QStringLiteral("\n\n");
    TestDialog dialog(openDialog(markdownDocument(text)));
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    const QString file = m_dir.filePath(QStringLiteral("again.pdf"));
    QVERIFY(dialog->writePdf(file));
    const int pages = pdfPageCount(file);
    const auto emptyCache = [] {
        DiagramNotifier::setCacheLimitKiB(0);
        DiagramNotifier::setCacheLimitKiB(64 * 1024);
    };
    emptyCache();
    int drawn = DiagramNotifier::renderCount();
    {
        HeldPool held;
        QTimer::singleShot(300, dialog, [&] { held.release(); });
        QVERIFY(dialog->writePdf(file));
        // (Each page painted once its diagrams were in.)
        for (int page = 0; page < markdown->pageCount(); ++page)
            QVERIFY2(!markdown->pageWaits(page), qPrintable(QString::number(page)));
    }
    QVERIFY(DiagramNotifier::renderCount() > drawn);
    QCOMPARE(pdfPageCount(file), pages);
    // The preview (its page's blocks let go, another page painted).
    QVERIFY(markdown->pageCount() >= 2);
    renderPage(dialog->pageSetup(), {}, *markdown, markdown->pageCount() - 1, 100);
    emptyCache();
    drawn = DiagramNotifier::renderCount();
    QSignalSpy redrawn(dialog.data(), &PrintDialog::previewChanged);
    {
        HeldPool held;
        dialog->grab(); // (The preview painted: waiting for its diagram.)
        QVERIFY(markdown->pageWaits(0));
        redrawn.clear();
    }
    QTRY_VERIFY(redrawn.count() > 0);
    QVERIFY(DiagramNotifier::renderCount() > drawn);
    dialog.reset();
}

// Printing stopped while it waits for a page to be ready to paint (its
// diagrams drawn again): nothing goes to the printer, whichever page waits,
// and nothing is left of the pages drawn ahead. (A printer job once begun is
// finished by ending it; Qt's PDF and CUPS printers cannot abort one.)
void TestPrinting::printingStoppedWhileWaitingSendsNothing()
{
    // (No room to keep pages as they are: each that may wait drawn ahead.)
    MarkdownSource::setKeptPageLimitKiB(0);
    const auto room = qScopeGuard([] { MarkdownSource::setKeptPageLimitKiB(-1); });
    // (A diagram on every page: each may wait.)
    QString text;
    for (int i = 0; i < 40; ++i)
        text += (i % 3 == 0 ? freshDiagram() + u'\n' : QString()) + paragraph(i, 40) + QStringLiteral("\n\n");
    MarkdownSource source(text, markdownOptions());
    QVERIFY(paginateWithDiagrams(source, letter().contentRect().size()));
    QVERIFY(source.pageCount() >= 2);
    QVERIFY(source.pageMayWait(0) && source.pageMayWait(1));
    // The folder pages were drawn ahead into: there, and gone afterwards.
    const auto leftNothing = [] {
        const QString used = printLastStagingDirectory();
        return !used.isEmpty() && !QDir(used).exists();
    };
    for (const int stop : {0, 1}) {
        QPrinter printer;
        printer.setOutputFormat(QPrinter::PdfFormat);
        const QString file = m_dir.filePath(QStringLiteral("stopped%1.pdf").arg(stop));
        QFile::remove(file);
        printer.setOutputFileName(file);
        QList<int> asked;
        const bool printed = printPages(printer, letter(), DocumentInfo(), source, {0, 1}, [&](int page) {
            asked.append(page);
            return page != stop;
        });
        QVERIFY(!printed);
        QVERIFY2(!QFile::exists(file), qPrintable(QStringLiteral("%1: %2 pages").arg(stop).arg(pdfPageCount(file))));
        QCOMPARE(asked.constLast(), stop);
        QVERIFY(leftNothing());
    }
    // Ready: each page asked about once, before the job begins; printed in
    // the order asked for, copies too.
    QPrinter printer;
    printer.setOutputFormat(QPrinter::PdfFormat);
    const QString file = m_dir.filePath(QStringLiteral("ready.pdf"));
    QFile::remove(file);
    printer.setOutputFileName(file);
    QList<int> asked;
    QVERIFY(printPages(printer, letter(), DocumentInfo(), source, {1, 0, 1}, [&](int page) {
        asked.append(page);
        return !QFile::exists(file);
    }));
    QCOMPARE(asked, QList<int>({1, 0}));
    QCOMPARE(pdfPageCount(file), 3);
    QVERIFY(printStagedBytes() > 0);
    QVERIFY(leftNothing());
    // Plain text never waits: printed straight, not drawn ahead.
    PlainTextSource plain(numberedLines(200), textOptions());
    plain.paginate(letter().contentRect().size());
    QFile::remove(file);
    asked.clear();
    QVERIFY(printPages(printer, letter(), DocumentInfo(), plain, {0, 1}, [&](int page) {
        asked.append(page);
        return true;
    }));
    QCOMPARE(pdfPageCount(file), 2);
    QCOMPARE(asked, QList<int>());
    QCOMPARE(printStagedBytes(), 0);
    QCOMPARE(printLastStagingDirectory(), QString());
}

// The pages drawn ahead print as painted directly (as far as a picture of
// them at 150 dots an inch can tell; with pdftoppm): text, a diagram,
// a table, a formula, code, a quote, header and footer.
void TestPrinting::stagedPagesPrintAsPainted()
{
    // (No room to keep pages as they are: each that may wait drawn ahead.)
    MarkdownSource::setKeptPageLimitKiB(0);
    const auto room = qScopeGuard([] { MarkdownSource::setKeptPageLimitKiB(-1); });
    const QString pdftoppm = QStandardPaths::findExecutable(QStringLiteral("pdftoppm"));
    if (pdftoppm.isEmpty())
        QSKIP("pdftoppm is not installed");
    QString text = hutDiagram + QStringLiteral("\n## Notes\n\nSome *emphasis*, **bold**, `code` and a [link](https://example.org).\n\n")
                   + QStringLiteral("- one\n- two\n\n| A | B |\n|---|---|\n| 1 | 2 |\n\n$$\\frac{a}{b} = \\sqrt{x}$$\n\n")
                   + QStringLiteral("```cpp\nint main() { return 0; }\n```\n\n> quoted\n\n");
    text += table(14) + u'\n';
    for (int i = 0; i < 30; ++i)
        text += paragraph(i, 40) + QStringLiteral("\n\n");
    MarkdownSource::Options o = markdownOptions();
    o.numberFigures = true;
    MarkdownSource source(text, o);
    PageSetup setup = letter();
    setup.header = Header::FileNameAndDate;
    setup.footer = Footer::PageOfTotal;
    QVERIFY(paginateWithDiagrams(source, setup.contentRect().size()));
    QList<int> pages;
    for (int page = 0; page < source.pageCount(); ++page)
        pages.append(page);
    QVERIFY(pages.size() >= 2);
    DocumentInfo info;
    info.name = QStringLiteral("notes.md");
    const auto print = [&](const QString &name, bool staged) {
        QPrinter printer(QPrinter::HighResolution);
        printer.setOutputFormat(QPrinter::PdfFormat);
        printer.setPageLayout(QPageLayout(setup.paper, setup.orientation, QMarginsF(), QPageLayout::Point));
        const QString file = m_dir.filePath(name);
        printer.setOutputFileName(file);
        const bool printed = staged ? printPages(printer, setup, info, source, pages, [](int) { return true; })
                                    : printPages(printer, setup, info, source, pages);
        return printed ? file : QString();
    };
    const QString direct = print(QStringLiteral("direct.pdf"), false);
    const QString staged = print(QStringLiteral("staged.pdf"), true);
    QVERIFY(!direct.isEmpty() && !staged.isEmpty());
    QCOMPARE(pdfPageCount(staged), pages.size());
    for (const QString &file : {direct, staged})
        QCOMPARE(QProcess::execute(pdftoppm, {QStringLiteral("-r"), QStringLiteral("150"), QStringLiteral("-png"), file, file}), 0);
    for (int page = 1; page <= pages.size(); ++page) {
        const auto image = [&](const QString &file) {
            QDir dir(m_dir.path());
            const QStringList found = dir.entryList({QFileInfo(file).fileName() + QStringLiteral("-*%1.png").arg(page)});
            return found.size() == 1 ? QImage(dir.filePath(found.constFirst())) : QImage();
        };
        const QImage a = image(direct);
        const QImage b = image(staged);
        QVERIFY(!a.isNull());
        QVERIFY2(a == b, qPrintable(QString::number(page)));
    }
}

// A long document of large diagrams (more drawings than the pages may hold
// at once) to a printer: each page waits for its diagrams and is drawn
// ahead, the pictures held never past the limit, and the job begins only
// after the last page is ready, waiting for nothing after that.
void TestPrinting::largePrinterJobsStayWithinTheLimit()
{
    QString text;
    for (int i = 0; i < 220; ++i)
        text += QStringLiteral("```mermaid\nflowchart LR\n  A%1[\"%2\"] --> B%1\n```\n\n").arg(i).arg(QString(750, u'W'));
    MarkdownSource source(text, markdownOptions());
    QVERIFY(paginateWithDiagrams(source, letter().contentRect().size()));
    QList<int> pages;
    for (int page = 0; page < source.pageCount(); ++page)
        pages.append(page);
    QPrinter printer;
    printer.setOutputFormat(QPrinter::PdfFormat);
    const QString file = m_dir.filePath(QStringLiteral("large.pdf"));
    QFile::remove(file);
    printer.setOutputFileName(file);
    qsizetype most = source.pictureBytes();
    bool begun = false;
    int waited = 0;
    QElapsedTimer timer;
    timer.start();
    const bool printed = printPages(printer, letter(), DocumentInfo(), source, pages, [&](int page) {
        begun = begun || QFile::exists(file);
        most = qMax(most, source.pictureBytes());
        while (source.pageWaits(page) && timer.elapsed() < 120000) {
            ++waited;
            most = qMax(most, source.pictureBytes());
            QTest::qWait(5);
        }
        most = qMax(most, source.pictureBytes());
        return !source.pageWaits(page);
    });
    most = qMax(most, source.pictureBytes());
    qInfo("%d pages, %lld MiB of pictures at most (limit %lld), %lld MiB on disk; waited %d times", int(pages.size()),
          qlonglong(most >> 20), qlonglong(MarkdownSource::pictureLimit >> 20), qlonglong(printStagedBytes() >> 20), waited);
    QVERIFY(printed);
    QVERIFY(!begun);
    QCOMPARE(pdfPageCount(file), pages.size());
    QVERIFY2(most <= MarkdownSource::pictureLimit, qPrintable(QString::number(most)));
}

// A page drawn ahead that cannot be written (the disk full): nothing is
// sent to the printer, and nothing drawn ahead is left.
void TestPrinting::printingSendsNothingWhenAPageCannotBeDrawnAhead()
{
    // (No room to keep pages as they are: each that may wait drawn ahead.)
    MarkdownSource::setKeptPageLimitKiB(0);
    const auto room = qScopeGuard([] { MarkdownSource::setKeptPageLimitKiB(-1); });
#ifndef Q_OS_LINUX
    QSKIP("Needs /dev/full (Linux)");
#else
    if (!QFileInfo::exists(QStringLiteral("/dev/full")))
        QSKIP("Needs /dev/full");
    QString text;
    for (int i = 0; i < 60; ++i)
        text += (i % 3 == 0 ? freshDiagram() + u'\n' : QString()) + paragraph(i, 40) + QStringLiteral("\n\n");
    MarkdownSource source(text, markdownOptions());
    QVERIFY(paginateWithDiagrams(source, letter().contentRect().size()));
    QVERIFY(source.pageCount() >= 3);
    QVERIFY(source.pageMayWait(1));
    QTemporaryDir staging;
    // (The second page's file: a disk with no room left.)
    QVERIFY(QFile::link(QStringLiteral("/dev/full"), staging.filePath(QStringLiteral("1.page"))));
    setPrintStagingDirectoryForTests(staging.path());
    const auto reset = qScopeGuard([] { setPrintStagingDirectoryForTests({}); });
    QPrinter printer;
    printer.setOutputFormat(QPrinter::PdfFormat);
    const QString file = m_dir.filePath(QStringLiteral("full.pdf"));
    QFile::remove(file);
    printer.setOutputFileName(file);
    QVERIFY(!printPages(printer, letter(), DocumentInfo(), source, {0, 1, 2}, [](int) { return true; }));
    QVERIFY2(!QFile::exists(file), qPrintable(QStringLiteral("%1 pages").arg(pdfPageCount(file))));
    QCOMPARE(QDir(staging.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System), QStringList());
#endif
}

// To a printer, only the pages that may wait (a diagram on them) are asked
// about before the job, and those are kept as they are (their diagrams
// held) and painted straight, not drawn ahead: drawing a page of photos
// ahead encoded each photo again (seconds apiece, the window frozen). A
// document of photos prints straight; with a diagram beside a photo, only
// its page is asked about, and drawn ahead only when there is no room to
// keep it.
void TestPrinting::onlyPagesThatMayWaitAreDrawnAhead()
{
    QTemporaryDir dir;
    QString text;
    for (int i = 0; i < 4; ++i) {
        QImage photo(1600, 1200, QImage::Format_RGB32);
        photo.fill(QColor(40 * i, 90, 160));
        QVERIFY(photo.save(dir.filePath(QStringLiteral("photo%1.png").arg(i))));
        text += QStringLiteral("![Photo %1](photo%1.png)\n\n").arg(i) + paragraph(i, 40) + QStringLiteral("\n\n");
    }
    const auto reset = qScopeGuard([] { MarkdownSource::setKeptPageLimitKiB(-1); });
    for (const int room : {-1, 0}) {
        MarkdownSource::setKeptPageLimitKiB(room);
        for (const bool diagram : {false, true}) {
            MarkdownSource::Options o = markdownOptions();
            o.baseDirectory = dir.path();
            MarkdownSource source((diagram ? hutDiagram + u'\n' : QString()) + text, o);
            QVERIFY(paginateWithDiagrams(source, letter().contentRect().size()));
            QList<int> pages;
            QList<int> mayWait;
            for (int page = 0; page < source.pageCount(); ++page) {
                pages.append(page);
                if (source.pageMayWait(page))
                    mayWait.append(page);
            }
            QVERIFY(pages.size() >= 2);
            QCOMPARE(mayWait, diagram ? QList<int>({0}) : QList<int>());
            // (The diagram's page has a photo too.)
            QVERIFY(std::any_of(source.items().begin(), source.items().end(), [](const MarkdownSource::Item &item) {
                return item.kind == MarkdownSource::Item::Kind::Picture && item.page == 0;
            }));
            QPrinter printer;
            printer.setOutputFormat(QPrinter::PdfFormat);
            const QString file = m_dir.filePath(QStringLiteral("photos.pdf"));
            QFile::remove(file);
            printer.setOutputFileName(file);
            QList<int> asked;
            QVERIFY(printPages(printer, letter(), DocumentInfo(), source, pages, [&](int page) {
                asked.append(page);
                return true;
            }));
            QCOMPARE(pdfPageCount(file), pages.size());
            QCOMPARE(asked, mayWait);
            QCOMPARE(printStagedBytes() > 0, diagram && room == 0);
        }
    }
}

// A page kept for a printer job (not drawn ahead) prints with its diagrams
// held as they were when it was ready, whatever is let go meanwhile (one
// block kept at a time) and whatever the diagrams' cache loses: nothing is
// drawn again, nor waited for, once the job begins.
// Parsed again (a choice that changes how the text reads), the source lets
// go the pages kept for a printer job: their rows are not the new ones.
void TestPrinting::keptPagesGoWhenParsedAgain()
{
    const QString text = freshDiagram() + u'\n' + paragraph(0, 40) + QStringLiteral("\n\n");
    MarkdownSource source(text, markdownOptions());
    const QSizeF size = letter().contentRect().size();
    QVERIFY(paginateWithDiagrams(source, size));
    QVERIFY(source.pageMayWait(0));
    QVERIFY(source.keepPage(0));
    QVERIFY(source.keptPageBytes() > 0);
    MarkdownSource::Options options = source.options();
    options.footnotesAtPageBottom = !options.footnotesAtPageBottom;
    source.setOptions(options);
    QVERIFY(paginateWithDiagrams(source, size));
    QCOMPARE(source.keptPageBytes(), 0);
    // Kept again, as the page now is.
    QVERIFY(source.pageMayWait(0));
    QVERIFY(source.keepPage(0));
    QVERIFY(source.keptPageBytes() > 0);
    source.releaseKeptPages();
    QCOMPARE(source.keptPageBytes(), 0);
}

void TestPrinting::keptPagesPrintTheirDiagrams()
{
    MarkdownSource::setBlockLimit(1);
    const auto reset = qScopeGuard([] { MarkdownSource::setBlockLimit(-1); });
    QString text;
    for (int i = 0; i < 40; ++i)
        text += (i % 3 == 0 ? freshDiagram() + u'\n' : QString()) + paragraph(i, 40) + QStringLiteral("\n\n");
    MarkdownSource source(text, markdownOptions());
    QVERIFY(paginateWithDiagrams(source, letter().contentRect().size()));
    QList<int> pages;
    for (int page = 0; page < source.pageCount(); ++page) {
        pages.append(page);
        QVERIFY(source.pageMayWait(page));
    }
    QVERIFY(pages.size() >= 2);
    QPrinter printer;
    printer.setOutputFormat(QPrinter::PdfFormat);
    const QString file = m_dir.filePath(QStringLiteral("kept.pdf"));
    QFile::remove(file);
    printer.setOutputFileName(file);
    int drawn = 0;
    QVERIFY(printPages(printer, letter(), DocumentInfo(), source, pages, [&](int page) {
        QElapsedTimer waited;
        waited.start();
        while (source.pageWaits(page) && waited.elapsed() < 30000)
            QTest::qWait(10);
        if (page == pages.constLast()) {
            // The last ready: the cache emptied before the job begins.
            DiagramNotifier::setCacheLimitKiB(0);
            DiagramNotifier::setCacheLimitKiB(64 * 1024);
            drawn = DiagramNotifier::renderCount();
        }
        return true;
    }));
    QCOMPARE(printStagedBytes(), 0);
    QCOMPARE(pdfPageCount(file), pages.size());
    QCOMPARE(DiagramNotifier::renderCount(), drawn);
}

void TestPrinting::cancelWhilePrintingWaitsCallsTheDiagramOff()
{
    const auto restore = qScopeGuard([] { DiagramNotifier::setAbandonedRenderGraceMs(300); });
    DiagramNotifier::setAbandonedRenderGraceMs(0);
    // The diagram waits behind the held pool: printing is still waiting for
    // it when Cancel is pressed, whatever the machine.
    HeldPool held;
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Plan\n\n") + slowDiagram())));
    dialog->setAttribute(Qt::WA_DeleteOnClose); // (As the app opens it.)
    dialog->show();
    const int cancels = DiagramNotifier::cancelledCount();
    const int renders = DiagramNotifier::renderCount();
    auto *cancel = dialog->findChild<QPushButton *>(QStringLiteral("cancel"));
    QVERIFY(cancel);
    bool enabled = false;
    QTimer::singleShot(0, cancel, [&] {
        enabled = cancel->isEnabled();
        cancel->click();
    });
    const QString file = m_dir.filePath(QStringLiteral("cancelled.pdf"));
    QVERIFY(!dialog->writePdf(file));
    QVERIFY(enabled);
    QVERIFY(!QFile::exists(file));
    QTRY_VERIFY(!dialog);
    QTest::qWait(50); // (The window's diagram called off, as no one's.)
    // Its one render, let go now, is the one called off.
    held.release();
    QTRY_COMPARE_WITH_TIMEOUT(DiagramNotifier::cancelledCount(), cancels + 1, 30000);
    QCOMPARE(DiagramNotifier::renderCount(), renders + 1);
}

void TestPrinting::webPicturesWaitAsks()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    PictureServer server;
    PrintDocument document;
    document.text = QStringLiteral("![Summit](%1)\n\n![Valley](%2)\n")
                        .arg(server.url(QStringLiteral("/hang/summit.jpg")), server.url(QStringLiteral("/hang/valley.jpg")));
    document.info.name = QStringLiteral("trip.md");
    document.markdown = true;
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->setDownloadWait(300);
    dialog->show();
    auto *pdf = dialog->findChild<QPushButton *>(QStringLiteral("pdf"));
    QStringList texts;
    QStringList informative;
    QStringList buttons;
    int asked = 0;
    bool busy = false;
    bool question = false;
    bool windowModal = false;
    bool parented = false;
    answerBoxes(dialog.get(), [&](QMessageBox *box) {
        ++asked;
        texts.append(box->text());
        informative.append(box->informativeText());
        busy = !pdf->isEnabled();
        question = box->icon() == QMessageBox::Question;
        windowModal = box->windowModality() == Qt::WindowModal;
        parented = box->parentWidget() == dialog;
        QStringList names;
        for (QAbstractButton *b : box->buttons())
            names.append(b->text());
        names.sort();
        buttons = names;
        buttonNamed(box, asked == 1 ? QStringLiteral("Keep Waiting") : QStringLiteral("Print Without Them"))->click();
        return asked < 2;
    });
    const QString file = m_dir.filePath(QStringLiteral("waited.pdf"));
    QVERIFY(dialog->writePdf(file));
    QCOMPARE(asked, 2);
    QCOMPARE(texts.value(0), QStringLiteral("2 pictures from the web are still downloading."));
    static const QRegularExpression said(QStringLiteral("^Waited \\d+ seconds? for summit\\.jpg from 127\\.0\\.0\\.1 and 1 more\\.$"));
    QVERIFY2(said.match(informative.value(0)).hasMatch(), qPrintable(informative.value(0)));
    QVERIFY(busy);
    QVERIFY(question);
    QVERIFY(windowModal);
    QVERIFY(parented);
    QCOMPARE(buttons, QStringList({QStringLiteral("Cancel"), QStringLiteral("Keep Waiting"),
                                   QStringLiteral("Print Without Them")}));
    QCOMPARE(pdfPageCount(file), 1);
    QVERIFY(pdf->isEnabled());
    dialog.reset();

    // One picture; Cancel: nothing is saved and the window stays usable.
    document.text = QStringLiteral("![Alone](%1)\n").arg(server.url(QStringLiteral("/hang/alone.jpg")));
    dialog.reset(openDialog(document));
    dialog->setDownloadWait(200);
    dialog->show();
    pdf = dialog->findChild<QPushButton *>(QStringLiteral("pdf"));
    texts.clear();
    informative.clear();
    asked = 0;
    bool singular = false;
    answerBoxes(dialog.get(), [&](QMessageBox *box) {
        ++asked;
        texts.append(box->text());
        informative.append(box->informativeText());
        singular = buttonNamed(box, QStringLiteral("Print Without It")) != nullptr;
        buttonNamed(box, QStringLiteral("Cancel"))->click();
        return false;
    });
    const QString none = m_dir.filePath(QStringLiteral("cancelled.pdf"));
    QString error;
    QVERIFY(!dialog->writePdf(none, &error));
    QVERIFY(error.isEmpty());
    QVERIFY(!QFile::exists(none));
    QCOMPARE(asked, 1);
    QVERIFY(singular);
    QCOMPARE(texts.value(0), QStringLiteral("1 picture from the web is still downloading."));
    static const QRegularExpression one(QStringLiteral("^Waited \\d+ seconds? for alone\\.jpg from 127\\.0\\.0\\.1\\.$"));
    QVERIFY2(one.match(informative.value(0)).hasMatch(), qPrintable(informative.value(0)));
    QVERIFY(dialog->isVisible());
    QVERIFY(pdf->isEnabled());
    dialog.reset();
}

// While printing waits for a download, the pages are laid out again when a
// picture comes in, not every 200 ms whether or not one did.
void TestPrinting::waitingLaysOutOnlyOnArrival()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    PictureServer server;
    PrintDocument document;
    document.text = QStringLiteral("# Trip\n\n![Summit](%1)\n\n").arg(server.url(QStringLiteral("/hang/summit.jpg")))
                    + sections(2);
    document.info.name = QStringLiteral("trip.md");
    document.markdown = true;
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->setDownloadWait(1200);
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QTRY_VERIFY(markdown->isComplete() && !markdown->downloading().isEmpty());
    const int before = markdown->renderCount();
    int atAsk = -1;
    bool without = false;
    answerBoxes(dialog.get(), [&](QMessageBox *box) {
        atAsk = markdown->renderCount();
        without = printWithout(box);
        return false;
    });
    const bool written = dialog->writePdf(m_dir.filePath(QStringLiteral("waiting.pdf")));
    QVERIFY(without);
    QVERIFY(written);
    QVERIFY(atAsk >= 0);
    QCOMPARE(atAsk - before, 0);
    dialog.reset();
}

// A selection that uses thousands of footnotes, of a document with
// thousands of tables: what it needs from the document is found by name and
// place, not by going over all of them for each (it took 2 s for 8,000 notes
// on a fast machine, 8 s for 16,000, and grew with the square).
// Downloaded pictures are never let go (their cache may have lost them):
// they count against the most the pages keep of decoded pictures, so that
// the files' pictures go instead (they were taken as let go, and as many
// bytes of files' pictures again were kept).
void TestPrinting::webPicturesCountAsHeld()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
        MarkdownSource::setPictureLimitKiB(-1);
    });
    PictureServer server;
    server.delay = 0;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage photo(120, 90, QImage::Format_RGB32);
    photo.fill(Qt::darkRed);
    QVERIFY(photo.save(dir.filePath(QStringLiteral("photo.png"))));
    QVERIFY(photo.save(dir.filePath(QStringLiteral("photo2.png"))));
    QString web;
    for (int i = 0; i < 3; ++i)
        web += QStringLiteral("![Web %1](%2)\n\n").arg(i).arg(server.url(QStringLiteral("/slow/web%1.png").arg(i)));
    const QString files = QStringLiteral("![File 1](photo.png)\n\nText.\n\n![File 2](photo2.png)\n");
    MarkdownSource::Options o;
    o.baseDirectory = dir.path();
    o.remoteImages = true;
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::Letter);
    const QSizeF size = setup.contentRect().size();
    // Laid out and painted: the bytes each holds.
    const auto held = [&](MarkdownSource &source) {
        source.paginate(size);
        QTRY_VERIFY_WITH_TIMEOUT(source.downloading().isEmpty(), 10000);
        if (source.isPending()) {
            source.picturesArrived();
            source.paginate(size);
        }
        for (int page = 0; page < source.pageCount(); ++page)
            renderPage(setup, DocumentInfo(), source, page, 300);
    };
    MarkdownSource webOnly(web, o);
    held(webOnly);
    const qsizetype webBytes = webOnly.pictureBytes();
    MarkdownSource fileOnly(QStringLiteral("![File 1](photo.png)\n"), o);
    held(fileOnly);
    const qsizetype fileBytes = fileOnly.pictureBytes();
    QVERIFY(fileBytes > 0);
    // Room for one file's picture, not for the downloads.
    const int limitKiB = int(fileBytes / 1024) + 1;
    QVERIFY2(webBytes > qsizetype(limitKiB) * 1024, qPrintable(QStringLiteral("%1 %2").arg(webBytes).arg(fileBytes)));
    MarkdownSource::setPictureLimitKiB(limitKiB);
    MarkdownSource both(web + files, o);
    held(both);
    QVERIFY(!both.isPending());
    QVERIFY2(both.pictureBytes() <= qMax(qsizetype(limitKiB) * 1024, webBytes),
             qPrintable(QStringLiteral("held %1, downloads %2, a file's %3").arg(both.pictureBytes()).arg(webBytes).arg(fileBytes)));
}

void TestPrinting::selectionOfManyNotesAndItemsIsQuick()
{
    const int n = 16000;
    QString text;
    for (int i = 0; i < n; ++i)
        text += QStringLiteral("w%1[^%1] ").arg(i);
    text += QStringLiteral("\n\n");
    for (int i = 0; i < n; ++i)
        text += QStringLiteral("[^%1]: Note %1.\n\n").arg(i);
    int added = 0;
    ThreadCpuTimer timer; // (This thread's processor time: a busy machine does not stretch it.)
    const QString selection = MarkdownSource::selectionText(text, 0, int(text.indexOf(QStringLiteral("\n\n"))), &added);
    const qint64 notes = timer.elapsed();
    QCOMPARE(added, 1);
    QVERIFY(selection.endsWith(QStringLiteral("[^%1]: Note %1.\n").arg(n - 1)));
    QCOMPARE(selection.count(QStringLiteral("]: Note ")), n);

    QString tables = QStringLiteral("Intro.\n\n");
    for (int i = 0; i < n; ++i)
        tables += QStringLiteral("| A%1 | B |\n|---|---|\n| 1 | 2 |\n\n").arg(i);
    MarkdownSource::Options o;
    o.documentItems = MarkdownSource::documentItems(tables, o);
    o.documentLine = 2;
    timer.restart();
    MarkdownSource part(tables.mid(8), o);
    part.beginPaginate(QSizeF(468, 648));
    const qint64 items = timer.elapsed();
    QCOMPARE(part.items().size(), n);
    QCOMPARE(part.items().constLast().id, o.documentItems->constLast().id);
    qInfo("%d notes: %lld ms; %d tables: %lld ms", n, notes, n, items);
    // (Generous, for slow machines: 0.4 s here, from 7.4 s.)
    QVERIFY2(notes < 3000, qPrintable(QString::number(notes)));
}

void TestPrinting::selectionKeepsDefinitions()
{
    // A selection's reference links and footnotes, defined elsewhere in the
    // document, print as in the whole document: links with their addresses,
    // and the footnotes it uses after it, numbered from 1 in the selection.
    PrintDocument document;
    document.text = QStringLiteral("Intro.\n\nSee [the site][ref] and a note[^n].\n\nMore[^m] and [x][ref].\n\n"
                                   "[ref]: https://example.org/page\n\n[^m]: Not used here.\n\n[^n]: The note text.\n");
    document.selectionStart = int(document.text.indexOf(QStringLiteral("See")));
    document.selectionEnd = int(document.text.indexOf(QStringLiteral("More")));
    document.info.name = QStringLiteral("notes.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    auto *links = dialog->findChild<QComboBox *>(QStringLiteral("linkAddresses"));
    links->setCurrentIndex(links->findData(QStringLiteral("after")));
    auto *range = dialog->findChild<QComboBox *>(QStringLiteral("pages"));
    range->setCurrentIndex(range->findData(int(PrintDialog::Range::Selection)));
    const auto *selection = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(selection && selection == dialog->selectionSource());
    QTRY_VERIFY(selection->isComplete());
    const QStringList texts = selection->renderedTexts();
    QCOMPARE(texts.size(), 2);
    QCOMPARE(texts.value(0).simplified(), QStringLiteral("See the site (https://example.org/page) and a note1."));
    QCOMPARE(texts.value(1).simplified(), QStringLiteral("1 The note text."));
    dialog.reset();

    // The text given to the renderer: the definitions after the selection.
    int added = -1;
    const QString text = MarkdownSource::selectionText(document.text, document.selectionStart, document.selectionEnd, &added);
    QCOMPARE(text, QStringLiteral("See [the site][ref] and a note[^n].\n\n[^n]: The note text.\n\n[ref]: https://example.org/page\n"));
    QCOMPARE(added, 2);
    // Nothing to add.
    QCOMPARE(MarkdownSource::selectionText(document.text, 0, 7, &added), QStringLiteral("Intro.\n"));
    QCOMPARE(added, -1);
    // A selection that leaves a code block open: as it is (what follows would
    // be part of the code).
    const QString open = QStringLiteral("```\ncode [^n]\n```\n\n[^n]: Note.\n");
    QCOMPARE(MarkdownSource::selectionText(open, 0, 14, &added), open.left(14));
    QCOMPARE(added, -1);
    // A footnote used by a footnote comes along too.
    const QString nested = QStringLiteral("A[^a].\n\n[^a]: See[^b].\n\n[^b]: Deeper.\n\n[^c]: Unused.\n");
    const QString withNotes = MarkdownSource::selectionText(nested, 0, 6, &added);
    QVERIFY(withNotes.contains(QStringLiteral("[^a]: See[^b].")));
    QVERIFY(withNotes.contains(QStringLiteral("[^b]: Deeper.")));
    QVERIFY(!withNotes.contains(QStringLiteral("Unused")));
    // A definition the selection takes part of is not added again.
    const QString partly = QStringLiteral("A[^a] and [x][ref].\n\n[^a]: The note text here.\n\n[ref]: https://example.org/page\n");
    const int inNote = int(partly.indexOf(QStringLiteral("text here")));
    const QString noteCut = MarkdownSource::selectionText(partly, 0, inNote, &added);
    QCOMPARE(noteCut.count(QStringLiteral("[^a]:")), 1);
    QCOMPARE(noteCut.count(QStringLiteral("[ref]:")), 1);
    const int inLink = int(partly.indexOf(QStringLiteral("example.org")));
    const QString linkCut = MarkdownSource::selectionText(partly, 0, inLink, &added);
    QCOMPARE(linkCut.count(QStringLiteral("[^a]:")), 1);
    QCOMPARE(linkCut.count(QStringLiteral("[ref]:")), 1);
    // Starting inside a definition the selection refers to later: the whole
    // definition is added (the picture is still a picture).
    const QString photo = QStringLiteral("Intro.\n\n[photo]: a.png\n\n![cap][photo]\n");
    const int inPhoto = int(photo.indexOf(QStringLiteral("a.png")));
    const QString photoCut = MarkdownSource::selectionText(photo, inPhoto, int(photo.size()), &added);
    QVERIFY2(photoCut.contains(QStringLiteral("[photo]: a.png")), qPrintable(photoCut));
    // Ending inside a definition it starts: all of it, once.
    const QString longNote = QStringLiteral("Text[^n].\n\n[^n]: First line\n    second line.\n\nAfter.\n");
    const QString noteEnd = MarkdownSource::selectionText(longNote, 0, int(longNote.indexOf(QStringLiteral("second"))), &added);
    QVERIFY2(noteEnd.contains(QStringLiteral("second line.")), qPrintable(noteEnd));
    QCOMPARE(noteEnd.count(QStringLiteral("[^n]:")), 1);
}

// A shape with a clip (a treemap label) is drawn only inside it and its
// parent clips, wherever the clip is moved to; shapes after it are not
// clipped, and the caller's own clipping still holds.
void TestPrinting::diagramShapesDrawnInsideTheirClips()
{
    core::DiagramDrawing d{};
    d.width = d.height = 100;
    // A rectangle over the whole drawing, in `color`, inside clip `clip`.
    const auto square = [&](quint32 color, int clip) {
        for (const auto &[x, y] : {std::pair{0.f, 0.f}, {100.f, 0.f}, {100.f, 100.f}, {0.f, 100.f}}) {
            d.verbs.push_back(d.verbs.empty() || d.verbs.back() == 4 ? 0 : 1);
            d.points.push_back(x);
            d.points.push_back(y);
        }
        d.verbs.push_back(4);
        core::DiagramShape s{};
        s.kind = 0;
        s.verbs_end = uint32_t(d.verbs.size());
        s.points_end = uint32_t(d.points.size());
        s.transform = {1, 0, 0, 1, 0, 0};
        s.color = color;
        s.opacity = 1;
        s.picture = -1;
        s.clip = clip;
        d.shapes.push_back(s);
    };
    // Clip 0: x 10 to 50, y 10 to 30 (a 20 x 10 one, moved and doubled).
    d.clips.push_back(core::DiagramClip{{0, 0, 20, 10}, {2, 0, 0, 2, 10, 10}, -1});
    // Clip 1: inside clip 0, x 40 to 90: x 40 to 50 is left.
    d.clips.push_back(core::DiagramClip{{40, 0, 50, 100}, {1, 0, 0, 1, 0, 0}, 0});
    square(0xff0000ff, 0); // Blue in clip 0.
    square(0xffff0000, 1); // Red in clip 1, over it.
    square(0x80008000, -1); // Half green over everything.
    const std::shared_ptr<const DiagramDrawing> clipped = DiagramDrawing::make(d);
    QVERIFY(clipped);
    square(0xffffff00, 7); // A clip that is not there: none.
    const std::shared_ptr<const DiagramDrawing> drawing = DiagramDrawing::make(d);
    QVERIFY(drawing);
    QImage image(100, 100, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        // The caller's clip: x below 45 only.
        painter.setClipRect(QRectF(0, 0, 45, 100));
        drawing->draw(painter, QRectF(0, 0, 100, 100));
    }
    // Yellow, the last one, everywhere it may be drawn: inside x < 45.
    QCOMPARE(image.pixelColor(5, 5), QColor(Qt::yellow));
    QCOMPARE(image.pixelColor(44, 95), QColor(Qt::yellow));
    QCOMPARE(image.pixelColor(46, 20), QColor(Qt::transparent));
    QCOMPARE(image.pixelColor(80, 80), QColor(Qt::transparent));
    // Without the yellow, the clipped shapes show.
    const QImage drawn = clipped->toImage(1);
    const auto similar = [](const QColor &a, const QColor &b) {
        return qAbs(a.red() - b.red()) <= 2 && qAbs(a.green() - b.green()) <= 2 && qAbs(a.blue() - b.blue()) <= 2
               && qAbs(a.alpha() - b.alpha()) <= 2;
    };
    const QColor halfGreen = QColor(0, 128, 0, 128);
    // Blue in clip 0 only, red where clip 1 is inside it, green over all.
    const QColor overBlue = drawn.pixelColor(20, 20);
    const QColor overRed = drawn.pixelColor(45, 20);
    QVERIFY2(overBlue.blue() > 100 && overBlue.red() < 10 && overBlue.alpha() == 255, qPrintable(overBlue.name(QColor::HexArgb)));
    QVERIFY2(overRed.red() > 100 && overRed.blue() < 10 && overRed.alpha() == 255, qPrintable(overRed.name(QColor::HexArgb)));
    for (const QPoint outside : {QPoint(5, 5), QPoint(20, 35), QPoint(55, 20), QPoint(70, 80)})
        QVERIFY2(similar(drawn.pixelColor(outside), halfGreen), qPrintable(drawn.pixelColor(outside).name(QColor::HexArgb)));
}

// A diagram's pictures are decoded once each, however often they are
// drawn, and a diagram with too many pixels of pictures is not made (it is
// "too large", as core says).
void TestPrinting::diagramPicturesDecodedOnce()
{
    QImage icon(64, 64, QImage::Format_ARGB32);
    icon.fill(Qt::red);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    QVERIFY(icon.save(&buffer, "PNG"));
    const auto bytes = [](const QByteArray &data) {
        rust::Vec<uint8_t> v;
        for (const char c : data)
            v.push_back(uint8_t(c));
        return v;
    };
    const auto shape = [](int picture) {
        core::DiagramShape s{};
        s.kind = 2;
        s.transform = {1, 0, 0, 1, 0, 0};
        s.opacity = 1;
        s.picture = picture;
        return s;
    };
    // 1000 copies of one picture (as a producer that does not share them
    // would hand over), each drawn once.
    core::DiagramDrawing copies{};
    copies.width = copies.height = 100;
    for (int i = 0; i < 1000; ++i) {
        copies.pictures.push_back(core::DiagramPicture{bytes(png), 64, 64});
        copies.shapes.push_back(shape(i));
    }
    const std::shared_ptr<const DiagramDrawing> drawing = DiagramDrawing::make(copies);
    QVERIFY(drawing);
    QVERIFY2(drawing->bytes() < 2 * 64 * 64 * 4 + 1000 * 1024, qPrintable(QString::number(drawing->bytes())));
    QImage drawn = drawing->toImage(1);
    QCOMPARE(drawn.pixelColor(10, 10), QColor(Qt::red));
    // Five pictures of 4096 x 4096 (headers only: they are not decoded).
    const auto bigEndian = [](QByteArray &out, quint32 v) {
        for (const int shift : {24, 16, 8, 0})
            out.append(char(v >> shift));
    };
    const auto crc32 = [](const QByteArray &data) {
        quint32 crc = 0xffffffffu;
        for (const char c : data) {
            crc ^= quint8(c);
            for (int k = 0; k < 8; ++k)
                crc = crc & 1 ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
        return ~crc;
    };
    core::DiagramDrawing big{};
    big.width = big.height = 100;
    for (int i = 0; i < 5; ++i) {
        QByteArray chunk("IHDR");
        bigEndian(chunk, 4096);
        bigEndian(chunk, quint32(4096 - i));
        chunk += QByteArray("\x08\x06\0\0\0", 5);
        QByteArray header("\x89PNG\r\n\x1a\n\0\0\0\x0d", 12);
        header += chunk;
        bigEndian(header, crc32(chunk));
        // (An empty IDAT and IEND: Qt reads the size up to the first IDAT.)
        for (const char *name : {"IDAT", "IEND"}) {
            bigEndian(header, 0);
            header += name;
            bigEndian(header, crc32(name));
        }
        QBuffer probe(&header);
        QCOMPARE(QImageReader(&probe).size(), QSize(4096, 4096 - i));
        big.pictures.push_back(core::DiagramPicture{bytes(header), 10, 10});
        big.shapes.push_back(shape(i));
    }
    QVERIFY(!DiagramDrawing::make(big));
}

void TestPrinting::diagramsPrintAsShapes()
{
    // A diagram prints as shapes (sharp at any zoom of the PDF), not as a
    // picture of it.
    PrintDocument document;
    document.text = hutDiagram;
    document.info.name = QStringLiteral("plan.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    const QString file = m_dir.filePath(QStringLiteral("plan.pdf"));
    QString error;
    QVERIFY2(dialog->writePdf(file, &error), qPrintable(error));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown && !markdown->isPending());
    QCOMPARE(markdown->pageContents(0).constLast().kind, md::RowKind::Picture);
    dialog.reset();
    QCOMPARE(pdfPageCount(file), 1);
    const QByteArray pdf = fileBytes(file);
    QVERIFY2(!pdf.contains("/Subtype /Image"), "the diagram printed as a picture");
    // Its boxes, arrows and letters: many curves (letter outlines).
    const QByteArray streams = pdfStreams(pdf);
    const qsizetype curves = streams.count(" c\n");
    QVERIFY2(curves > 300, qPrintable(QString::number(curves)));
}

void TestPrinting::graphvizDiagramsPrintAsShapes()
{
    // A Graphviz diagram is a figure of the document, printed as shapes
    // like a Mermaid one.
    PrintDocument document;
    document.text = QStringLiteral("# Plan\n\n```dot\ndigraph {\n  rankdir=LR;\n  Hut -> Ridge -> Shoulder -> Summit\n}\n```\n");
    document.info.name = QStringLiteral("plan.md");
    document.markdown = true;
    TestDialog dialog(openDialog(document));
    const QString file = m_dir.filePath(QStringLiteral("graph.pdf"));
    QString error;
    QVERIFY2(dialog->writePdf(file, &error), qPrintable(error));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown && !markdown->isPending());
    QCOMPARE(markdown->pageContents(0).constLast().kind, md::RowKind::Picture);
    QCOMPARE(dialog->items().size(), 1);
    QCOMPARE(dialog->items().constFirst().kind, MarkdownSource::Item::Kind::Diagram);
    QVERIFY(!dialog->items().constFirst().themed);
    dialog.reset();
    const QByteArray pdf = fileBytes(file);
    QVERIFY2(!pdf.contains("/Subtype /Image"), "the diagram printed as a picture");
    const qsizetype curves = pdfStreams(pdf).count(" c\n");
    QVERIFY2(curves > 100, qPrintable(QString::number(curves)));
}

void TestPrinting::diagramPreviewKeepsThinLines()
{
    // The preview shows a page at a screen's size: a diagram there is what a
    // finer rendering shows, made smaller, with every line and letter
    // whole. (Its picture made for print, four times finer, lost lines and
    // parts of letters when drawn that much smaller: "Hut" read "Ilut",
    // "East trail" "Fast trail".)
    MarkdownSource source(hutDiagram, markdownOptions());
    const PageSetup setup = letter();
    QVERIFY(paginateWithDiagrams(source, setup.contentRect().size()));
    const int width = 850; // 100 pixels an inch, as the report's preview.
    const QRect rect = diagramRect(source, setup, width);
    QVERIFY(!rect.isEmpty());
    const QImage page = renderPage(setup, DocumentInfo(), source, 0, width);
    const QImage fine = renderPage(setup, DocumentInfo(), source, 0, width * 4)
                            .scaled(page.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    int differ = 0;
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x)
            differ += qAbs(qGray(page.pixel(x, y)) - qGray(fine.pixel(x, y))) > 48;
    }
    const int area = rect.width() * rect.height();
    QVERIFY2(differ < area / 200, qPrintable(QStringLiteral("%1 of %2 pixels differ").arg(differ).arg(area)));
}

void TestPrinting::photoPreviewKeepsThinLines()
{
    // A photo shown much smaller in the preview is averaged, not sampled:
    // each of its fine lines shows as a light grey line (as much ink as it
    // covers), none black, none gone.
    QImage stripes(1400, 200, QImage::Format_RGB32);
    stripes.fill(Qt::white);
    for (int x = 0; x < stripes.width(); x += 7)
        for (int y = 0; y < stripes.height(); ++y)
            stripes.setPixel(x, y, qRgb(0, 0, 0));
    QVERIFY(stripes.save(m_dir.filePath(QStringLiteral("stripes.png"))));
    MarkdownSource::Options options = markdownOptions();
    options.baseDirectory = m_dir.path();
    MarkdownSource source(QStringLiteral("![stripes](stripes.png)\n"), options);
    const PageSetup setup = letter();
    source.paginate(setup.contentRect().size());
    const QImage page = renderPage(setup, DocumentInfo(), source, 0, 850);
    // The picture's rows: the first run of rows with ink across the content.
    const auto inked = [&](int y) {
        int n = 0;
        for (int x = 110; x < 740; ++x)
            n += qGray(page.pixel(x, y)) < 250;
        return n > 40;
    };
    int top = 0;
    while (top < page.height() && !inked(top))
        ++top;
    QVERIFY(top < page.height());
    int bottom = top;
    while (bottom + 1 < page.height() && inked(bottom + 1))
        ++bottom;
    const int row = (top + bottom) / 2;
    // 200 lines across the picture's width: count the dark dips along the row.
    int low = 255, dips = 0;
    int left = 0, right = page.width() - 1;
    while (left < right && qGray(page.pixel(left, row)) >= 250)
        ++left;
    while (right > left && qGray(page.pixel(right, row)) >= 250)
        --right;
    for (int x = left + 1; x < right; ++x) {
        const int g = qGray(page.pixel(x, row));
        low = qMin(low, g);
        if (g < 240 && g <= qGray(page.pixel(x - 1, row)) && g < qGray(page.pixel(x + 1, row)))
            ++dips;
    }
    QVERIFY2(low > 60, qPrintable(QStringLiteral("a line drawn black (grey %1)").arg(low)));
    QVERIFY2(dips >= 190, qPrintable(QStringLiteral("%1 of 200 lines left").arg(dips)));
}

void TestPrinting::darkDiagramsPrintLight()
{
    // The dark diagram theme prints as the default one: no dark background
    // on paper.
    Settings &settings = Settings::instance();
    const QString mermaid = settings.text(key::mermaidTheme);
    settings.setValue(key::mermaidTheme, QStringLiteral("dark"));
    MarkdownSource source(hutDiagram, markdownOptions());
    const PageSetup setup = letter();
    QVERIFY(paginateWithDiagrams(source, setup.contentRect().size()));
    const QRect rect = diagramRect(source, setup, 612);
    QVERIFY(!rect.isEmpty());
    const QImage page = renderPage(setup, DocumentInfo(), source, 0, 612);
    const auto [darkest, mean] = greys(page, rect);
    QVERIFY2(darkest < 120, qPrintable(QString::number(darkest))); // The diagram is there,
    QVERIFY2(mean > 200, qPrintable(QString::number(mean)));      // on white.
    // So does a diagram that picks the dark theme itself.
    settings.setValue(key::mermaidTheme, QStringLiteral("auto"));
    QString own = hutDiagram;
    own.replace(QStringLiteral("```mermaid\n"), QStringLiteral("```mermaid\n%%{init: {'theme': 'dark'}}%%\n"));
    MarkdownSource ownSource(own, markdownOptions());
    QVERIFY(paginateWithDiagrams(ownSource, setup.contentRect().size()));
    const QRect ownRect = diagramRect(ownSource, setup, 612);
    QVERIFY(!ownRect.isEmpty());
    const auto [ownDarkest, ownMean] = greys(renderPage(setup, DocumentInfo(), ownSource, 0, 612), ownRect);
    QVERIFY2(ownDarkest < 120, qPrintable(QString::number(ownDarkest)));
    QVERIFY2(ownMean > 200, qPrintable(QString::number(ownMean)));
    settings.setValue(key::mermaidTheme, mermaid);
}

// A page of `markdown` printed with the body text `bodyPoints` big, and the
// diagram text size setting at `diagramPoints`.
static QImage pageWithDiagramText(const QString &markdown, qreal bodyPoints, int diagramPoints)
{
    Settings::instance().setValue(key::diagramFontSize, diagramPoints);
    MarkdownSource::Options options = markdownOptions();
    options.sizes.body = bodyPoints;
    MarkdownSource source(markdown, options);
    const PageSetup setup = letter();
    if (!paginateWithDiagrams(source, setup.contentRect().size()))
        return {};
    return renderPage(setup, DocumentInfo(), source, 0, 612);
}

void TestPrinting::diagramTextSizeIsInPoints()
{
    // N points of diagram text is as big as N points of body text: a page is
    // laid out in units of 1/96 inch (as a 96 dpi screen's pixels), so 12 pt
    // of diagram text is a font size of 16.
    const auto restore = qScopeGuard([] { Settings::instance().reset(key::diagramFontSize); });
    QString own = hutDiagram;
    own.replace(QStringLiteral("```mermaid\n"),
                QStringLiteral("```mermaid\n%%{init: {'themeVariables': {'fontSize': '16px'}}}%%\n"));
    const QImage set = pageWithDiagramText(hutDiagram, 12, 12);
    const QImage said = pageWithDiagramText(own, 12, 0);
    const QImage automatic = pageWithDiagramText(hutDiagram, 12, 0);
    QVERIFY(!set.isNull() && !said.isNull() && !automatic.isNull());
    QVERIFY(set == said);
    QVERIFY(set != automatic);
    // Points are points whatever the body text: 12 pt is 16 units on a page
    // with 24 pt body text too.
    QVERIFY(pageWithDiagramText(hutDiagram, 24, 12) == pageWithDiagramText(own, 24, 0));
}

void TestPrinting::diagramTextSizeChangesThePrintedDiagram()
{
    const auto restore = qScopeGuard([] { Settings::instance().reset(key::diagramFontSize); });
    const QImage automatic = pageWithDiagramText(hutDiagram, 0, 0);
    const QImage large = pageWithDiagramText(hutDiagram, 0, 30);
    QVERIFY(!automatic.isNull() && !large.isNull());
    QVERIFY(automatic != large);
}

// The tabbed Print window ------------------------------------------------------

namespace {

// Answers the next message box by the text of one of its buttons, keeping
// its text and detail (and a picture of it in `shot`, if given).
void answerBoxWith(QObject *context, const QString &button, QString *text = nullptr, QString *detail = nullptr,
                   const QString &shot = {}, Qt::TextFormat *format = nullptr)
{
    auto *timer = new QTimer(context);
    timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, button, text, detail, shot, format] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box || !box->isVisible())
            return;
        timer->stop();
        timer->deleteLater();
        if (text)
            *text = box->text();
        if (detail)
            *detail = box->informativeText();
        if (format)
            *format = box->textFormat();
        if (!shot.isEmpty())
            box->grab().save(shot);
        for (QAbstractButton *b : box->buttons()) {
            if (b->text() == button) {
                b->click();
                return;
            }
        }
        box->reject();
    });
    timer->start();
}

// Whether a message box shows within `ms` (it is then closed).
bool boxShows(int ms = 300)
{
    bool shown = false;
    QTimer timer;
    timer.setInterval(10);
    QObject::connect(&timer, &QTimer::timeout, [&shown] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            shown = true;
            box->reject();
        }
    });
    timer.start();
    QTest::qWait(ms);
    return shown;
}

PrintDocument markdownDocument(const QString &text, const QString &path)
{
    PrintDocument document;
    document.text = text;
    document.info.name = path.isEmpty() ? QStringLiteral("notes.md") : QFileInfo(path).fileName();
    document.info.path = path;
    document.markdown = true;
    return document;
}

// The x ranges (in pixels) of the columns of `rect` with ink in them.
QList<std::pair<int, int>> inkRuns(const QImage &image, const QRect &rect)
{
    QList<std::pair<int, int>> runs;
    int start = -1;
    for (int x = rect.left(); x <= rect.right() + 1; ++x) {
        const bool ink = x <= rect.right() && hasInk(image, QRect(x, rect.top(), 1, rect.height()));
        if (ink && start < 0)
            start = x;
        if (!ink && start >= 0) {
            runs.append({start, x - 1});
            start = -1;
        }
    }
    return runs;
}

// The y ranges (in pixels) of the rows of `rect` with ink in them: its lines
// of text.
QList<std::pair<int, int>> inkLines(const QImage &image, const QRect &rect)
{
    QList<std::pair<int, int>> lines;
    int start = -1;
    for (int y = rect.top(); y <= rect.bottom() + 1; ++y) {
        const bool ink = y <= rect.bottom() && hasInk(image, QRect(rect.left(), y, rect.width(), 1));
        if (ink && start < 0)
            start = y;
        if (!ink && start >= 0) {
            lines.append({start, y - 1});
            start = -1;
        }
    }
    return lines;
}

// A row of a page, in pixels of an image `scale` pixels a point.
QRect placedRect(const MarkdownSource::Placed &placed, const PageSetup &setup, qreal scale)
{
    const QRectF content = setup.contentRect();
    return QRectF(content.left() * scale, (content.top() + placed.top) * scale, content.width() * scale,
                  placed.height * scale)
        .toAlignedRect()
        .adjusted(0, 1, 0, -1);
}

// The first block of `kind` on a page.
std::optional<MarkdownSource::Placed> firstOf(const MarkdownSource &source, int page, std::function<bool(const MarkdownSource::Placed &)> is)
{
    for (const MarkdownSource::Placed &p : source.pageContents(page)) {
        if (is(p))
            return p;
    }
    return std::nullopt;
}

int colouredPixels(const QImage &image, const QRect &rect)
{
    int count = 0;
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x) {
            const QColor c = image.pixelColor(x, y);
            if (qMax(c.red(), qMax(c.green(), c.blue())) - qMin(c.red(), qMin(c.green(), c.blue())) > 40)
                ++count;
        }
    }
    return count;
}

const QString codeSample = QStringLiteral("Before.\n\n```python\nx\nx\nx\n```\n\nAfter.\n");

} // namespace

void TestPrinting::tabsOnlyInThePrintWindow()
{
    // An editor-like tab bar outside the Print window keeps the editor's look.
    QTabBar outside;
    outside.addTab(QStringLiteral("notes.md"));
    outside.show();
    QVERIFY(QTest::qWaitForWindowExposed(&outside));
    const int editorHeight = outside.tabRect(0).height();
    QVERIFY2(editorHeight >= 30, qPrintable(QString::number(editorHeight)));

    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Title\n\nText.\n"))));
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    auto *tabs = dialog->findChild<QTabWidget *>(QStringLiteral("PrintTabs"));
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(tabs->tabText(0), QStringLiteral("Page and Text"));
    QCOMPARE(tabs->tabText(1), QStringLiteral("Figures and Tables"));
    QCOMPARE(tabs->tabText(2), QStringLiteral("Code and More"));
    // Compact: about 22 pixels high, the selected one with its accent line.
    const int height = tabs->tabBar()->tabRect(0).height();
    QVERIFY2(height >= 20 && height <= 26, qPrintable(QString::number(height)));
    QCOMPARE(outside.tabRect(0).height(), editorHeight);
    // Selected: the pane's colour; the others the status bar's.
    const QImage bar = tabs->tabBar()->grab().toImage();
    const qreal ratio = bar.devicePixelRatio();
    const QRect second = tabs->tabBar()->tabRect(1);
    const QPoint inSelected(qRound(4 * ratio), qRound((tabs->tabBar()->tabRect(0).bottom() - 3) * ratio));
    const QPoint inOther(qRound((second.left() + 4) * ratio), qRound((second.bottom() - 3) * ratio));
    QCOMPARE(bar.pixelColor(inSelected), theme::color(theme::Role::surface));
    QCOMPARE(bar.pixelColor(inOther), theme::color(theme::Role::statusBar));
    QCOMPARE(bar.pixelColor(QPoint(qRound(second.center().x() * ratio) - qRound(second.width() * ratio), 0)),
             theme::color(theme::Role::switchOn));
    // The preview goes with the tab shown.
    QWidget *pane = dialog->findChild<QWidget *>(QStringLiteral("PrintPreviewPane"));
    QCOMPARE(pane->parentWidget(), tabs->widget(0));
    tabs->setCurrentIndex(2);
    QCOMPARE(pane->parentWidget(), tabs->widget(2));
    QVERIFY(pane->isVisible());
    // The Figures and Tables tab: its list, its choices, then the preview.
    tabs->setCurrentIndex(1);
    auto *figures = static_cast<QHBoxLayout *>(tabs->widget(1)->layout());
    QCOMPARE(figures->itemAt(0)->widget()->objectName(), QStringLiteral("PrintItems"));
    QCOMPARE(figures->itemAt(1)->widget()->objectName(), QStringLiteral("PrefScroll"));
    QCOMPARE(figures->itemAt(2)->widget(), pane);
    dialog.reset();
}

void TestPrinting::windowSizedFromTheScreen()
{
    PrintDocument document;
    document.text = numberedLines(20);
    TestDialog dialog(openDialog(document));
    const QRect available = dialog->screen()->availableGeometry();
    QVERIFY(dialog->width() <= available.width());
    QVERIFY(dialog->height() <= available.height());
    QCOMPARE(dialog->height(), qMin(available.height(), qBound(480, int(available.height() * 0.8), 1000)));
    QVERIFY(dialog->width() >= qMin(available.width(), int(available.width() * 0.8)));
    // Not the old fixed size.
    QVERIFY(dialog->size() != QSize(880, 620));
    dialog.reset();
}

void TestPrinting::optionsScrollWhenShort()
{
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Title\n\nText.\n"))));
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    dialog->resize(dialog->width(), dialog->minimumHeight());
    QTest::qWait(50);
    auto *scroll = dialog->findChild<QTabWidget *>()->widget(0)->findChild<QScrollArea *>(QStringLiteral("PrefScroll"));
    QVERIFY(scroll);
    QCOMPARE(scroll->width(), 390);
    QVERIFY2(scroll->verticalScrollBar()->maximum() > 0, qPrintable(QString::number(scroll->height())));
    // The preview is on the right of the choices.
    QWidget *pane = dialog->findChild<QWidget *>(QStringLiteral("PrintPreviewPane"));
    QVERIFY(pane->mapTo(dialog, QPoint()).x() > scroll->mapTo(dialog, QPoint()).x() + 380);
    dialog.reset();
}

void TestPrinting::plainTextKeepsOnePage()
{
    PrintDocument document;
    document.text = numberedLines(40);
    document.info.name = QStringLiteral("lines.txt");
    document.info.path = m_dir.filePath(QStringLiteral("lines.txt"));
    TestDialog dialog(openDialog(document));
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QVERIFY(!dialog->findChild<QTabWidget *>());
    QVERIFY(!dialog->findChild<QComboBox *>(QStringLiteral("startFrom")));
    QVERIFY(!dialog->savesSettingsFiles());
    QVERIFY(dialog->findChild<QWidget *>(QStringLiteral("textSection"))->isVisible());
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("codeLines")));
    // Today's choices, and the preview on the right.
    for (const char *name : {"pages", "paper", "orientation", "margins", "header", "footer", "fontSize"})
        QVERIFY2(dialog->findChild<QComboBox *>(QLatin1String(name)), name);
    auto *scroll = dialog->findChild<QScrollArea *>(QStringLiteral("PrefScroll"));
    QWidget *pane = dialog->findChild<QWidget *>(QStringLiteral("PrintPreviewPane"));
    QVERIFY(pane->mapTo(dialog, QPoint()).x() > scroll->mapTo(dialog, QPoint()).x());
    // Nothing is asked before printing.
    QVERIFY(dialog->saveSettingsIfChanged());
    dialog.reset();
}

// The preview draws a page twice as large and averages it down, but not
// where that takes too much memory: at 200% on a screen of 2 pixels a
// point, an A4 page was drawn in 228 MiB, an A0 one (a saved print setup
// may name any paper) in 914 MiB, at every change.
void TestPrinting::previewMemoryIsBounded()
{
    constexpr qint64 budget = 16 * 1024 * 1024; // Pixels drawn at most (64 MiB)
    const auto zoomed = [](const QSizeF &paper, qreal zoom, qreal ratio) {
        return qRound(paper.width() * zoom * 96 / 72 * ratio);
    };
    const QSizeF a4 = QPageSize(QPageSize::A4).size(QPageSize::Point);
    const QSizeF a0 = QPageSize(QPageSize::A0).size(QPageSize::Point);
    const QSizeF huge(14400, 14400); // (The largest PDF page.)
    struct Case
    {
        const char *name;
        QSizeF paper;
        int width;
        bool full; // Drawn as wide as asked
    };
    const Case cases[] = {
        {"A4 fitted", a4, 1200, true},
        {"A4 at 100%, 2 pixels a point", a4, zoomed(a4, 1, 2), true},
        {"A4 at 200%, 2 pixels a point", a4, zoomed(a4, 2, 2), true},
        {"A0 at 200%, 2 pixels a point", a0, zoomed(a0, 2, 2), false},
        {"huge at 200%, 2 pixels a point", huge, zoomed(huge, 2, 2), false},
    };
    for (const Case &c : cases) {
        const PageRaster raster = pageRaster(c.paper, c.width);
        const qint64 drawn = qint64(raster.size.width()) * raster.size.height() * raster.over * raster.over;
        QVERIFY2(drawn <= budget, qPrintable(QStringLiteral("%1: %2 pixels").arg(QLatin1String(c.name)).arg(drawn)));
        QVERIFY2((raster.size.width() == c.width) == c.full, c.name);
        // The page's shape kept.
        QVERIFY2(qAbs(raster.size.height() - c.paper.height() * raster.size.width() / c.paper.width()) <= 1, c.name);
    }
    // Small pages still twice as large, for their fine lines.
    QCOMPARE(pageRaster(a4, 1200).over, 2);
    // And what is drawn is what was planned.
    PageSetup setup;
    setup.paper = QPageSize(QPageSize::A0);
    PlainTextSource source(numberedLines(20), textOptions());
    source.paginate(setup.contentRect().size());
    const int width = zoomed(a0, 2, 2);
    QCOMPARE(renderPage(setup, DocumentInfo(), source, 0, width).size(), pageRaster(a0, width).size);
}

void TestPrinting::previewZooms()
{
    TestDialog dialog(openDialog(markdownDocument(sections(4))));
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    auto *zoom = dialog->findChild<QComboBox *>(QStringLiteral("zoom"));
    QCOMPARE(zoom->count(), 4);
    QCOMPARE(zoom->itemText(0), QStringLiteral("Fit page"));
    QCOMPARE(zoom->itemText(1), QStringLiteral("100%"));
    QCOMPARE(zoom->itemText(2), QStringLiteral("150%"));
    QCOMPARE(zoom->itemText(3), QStringLiteral("200%"));
    auto *scroll = dialog->findChild<QScrollArea *>(QStringLiteral("PrintPreviewScroll"));
    QWidget *preview = dialog->previewWidget();
    // Fitted: nothing to scroll.
    QCOMPARE(dialog->zoom(), 0.0);
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(scroll->verticalScrollBar()->maximum(), 0);
    // 200%: twice the page's size on the screen, scrolled in the pane.
    zoom->setCurrentIndex(3);
    QCOMPARE(dialog->zoom(), 2.0);
    const int pageWidth = qRound(612 * 2 * preview->logicalDpiX() / 72.0);
    QVERIFY2(preview->width() >= pageWidth, qPrintable(QString::number(preview->width())));
    QVERIFY(scroll->horizontalScrollBar()->maximum() > 0);
    QVERIFY(scroll->verticalScrollBar()->maximum() > 0);
    // − and +.
    auto *out = dialog->findChild<QToolButton *>(QStringLiteral("zoomOut"));
    auto *in = dialog->findChild<QToolButton *>(QStringLiteral("zoomIn"));
    QVERIFY(!in->isEnabled());
    out->click();
    QCOMPARE(dialog->zoom(), 1.5);
    QCOMPARE(zoom->currentText(), QStringLiteral("150%"));
    out->click();
    out->click();
    QCOMPARE(dialog->zoom(), 0.0);
    QVERIFY(!out->isEnabled());
    // Ctrl + the wheel over the page zooms; the wheel alone does not.
    const QPointF at(preview->width() / 2.0, preview->height() / 2.0);
    QWheelEvent up(at, preview->mapToGlobal(at), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::ControlModifier,
                   Qt::NoScrollPhase, false);
    QApplication::sendEvent(preview, &up);
    QCOMPARE(dialog->zoom(), 1.0);
    QWheelEvent plain(at, preview->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(preview, &plain);
    QCOMPARE(dialog->zoom(), 1.0);
    QWheelEvent down(at, preview->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::ControlModifier,
                     Qt::NoScrollPhase, false);
    QApplication::sendEvent(preview, &down);
    QCOMPARE(dialog->zoom(), 0.0);
    dialog.reset();
}

void TestPrinting::codeLineNumbers()
{
    const PageSetup setup = letter();
    const qreal scale = 2;
    const auto runs = [&](bool numbers) {
        MarkdownSource::Options options = markdownOptions();
        options.codeLineNumbers = numbers;
        options.codeShading = false; // (Only the text is ink.)
        MarkdownSource source(codeSample, options);
        source.paginate(setup.contentRect().size());
        const auto code = firstOf(source, 0, [](const MarkdownSource::Placed &p) { return p.firstLine == 2; });
        const QImage page = renderPage(setup, DocumentInfo(), source, 0, qRound(612 * scale));
        // The lines of x's: between the fences, the first and last lines
        // drawn. (Not a share of the block's height: the block also holds
        // its padding and the gap under it, and where the lines fall in it
        // depends on the font.)
        QRect box = placedRect(*code, setup, scale);
        const QList<std::pair<int, int>> lines = inkLines(page, box);
        if (lines.size() < 3)
            return QList<std::pair<int, int>>();
        box.setTop(lines.constFirst().second + 1);
        box.setBottom(lines.constLast().first - 1);
        return inkRuns(page, box);
    };
    // Without: the x's, one under the other.
    const QList<std::pair<int, int>> plain = runs(false);
    QCOMPARE(plain.size(), 1);
    // With: the numbers in a gutter, then the text further right.
    const QList<std::pair<int, int>> numbered = runs(true);
    QVERIFY2(numbered.size() >= 2, qPrintable(QString::number(numbered.size())));
    QVERIFY(numbered.constLast().first > plain.constFirst().first + 10);
    // Indented code is numbered too; a heading is not code.
    MarkdownSource::Options options = markdownOptions();
    options.codeLineNumbers = true;
    MarkdownSource heading(QStringLiteral("# Heading\n"), options);
    heading.paginate(setup.contentRect().size());
    MarkdownSource plainHeading(QStringLiteral("# Heading\n"), markdownOptions());
    plainHeading.paginate(setup.contentRect().size());
    QCOMPARE(renderPage(setup, DocumentInfo(), heading, 0, 612), renderPage(setup, DocumentInfo(), plainHeading, 0, 612));
}

void TestPrinting::codeLongLines()
{
    const PageSetup setup = letter();
    const QString text = QStringLiteral("```\nx = ") + QStringLiteral("abcdefghij ").repeated(40)
                         + QStringLiteral("\ny = 1\n```\n");
    QHash<int, qreal> heights;
    QHash<int, QImage> pages;
    for (const CodeLines lines : {CodeLines::Wrap, CodeLines::Shrink, CodeLines::Cut}) {
        MarkdownSource::Options options = markdownOptions();
        options.codeLines = lines;
        MarkdownSource source(text, options);
        source.paginate(setup.contentRect().size());
        while (source.mathDrawing() > 0) {
            math::waitForSettled();
            source.picturesArrived();
            source.paginate(setup.contentRect().size());
        }
        const QList<MarkdownSource::Placed> placed = source.pageContents(0);
        QCOMPARE(placed.size(), 1);
        heights[int(lines)] = placed.constFirst().height;
        pages[int(lines)] = renderPage(setup, DocumentInfo(), source, 0, 612);
    }
    // Wrapped: many lines; shrunk: one line made smaller; cut off: one line.
    QVERIFY2(heights[int(CodeLines::Wrap)] > heights[int(CodeLines::Cut)] + 20,
             qPrintable(QStringLiteral("%1 %2").arg(heights[int(CodeLines::Wrap)]).arg(heights[int(CodeLines::Cut)])));
    QVERIFY2(heights[int(CodeLines::Cut)] > heights[int(CodeLines::Shrink)] + 5,
             qPrintable(QStringLiteral("%1 %2").arg(heights[int(CodeLines::Cut)]).arg(heights[int(CodeLines::Shrink)])));
    // Neither prints past the margin; cut off, the line runs to the box's edge.
    for (const QImage &page : std::as_const(pages))
        QVERIFY(!hasInk(page, QRect(541, 72, 70, 200)));
    QVERIFY(hasInk(pages[int(CodeLines::Cut)], QRect(520, 72, 18, 80)));
}

void TestPrinting::codeColoursAndShading()
{
    const PageSetup setup = letter();
    const QString text = QStringLiteral("```python\ndef feasible(a, b):\n    return \"yes\" if a <= b else 42  # note\n```\n");
    const auto page = [&](bool colours, bool shading, QRect *box) {
        MarkdownSource::Options options = markdownOptions();
        options.codeColors = colours;
        options.codeShading = shading;
        MarkdownSource source(text, options);
        source.paginate(setup.contentRect().size());
        while (source.mathDrawing() > 0) {
            math::waitForSettled();
            source.picturesArrived();
            source.paginate(setup.contentRect().size());
        }
        *box = placedRect(source.pageContents(0).constFirst(), setup, 2);
        return renderPage(setup, DocumentInfo(), source, 0, 612 * 2);
    };
    QRect box;
    const QImage visual = page(true, true, &box);
    QVERIFY2(colouredPixels(visual, box) > 20, qPrintable(QString::number(colouredPixels(visual, box))));
    const QImage blackAndWhite = page(false, true, &box);
    QCOMPARE(colouredPixels(blackAndWhite, box), 0);
    QVERIFY(hasInk(blackAndWhite, box));
    // The shading: a light grey in the box's empty right part, or the paper.
    const QPoint empty(box.right() - 20, box.center().y());
    QVERIFY2(qGray(visual.pixel(empty)) < 252, qPrintable(QString::number(qGray(visual.pixel(empty)))));
    const QImage unshaded = page(true, false, &box);
    QCOMPARE(qGray(unshaded.pixel(empty)), 255);
}

void TestPrinting::footnoteAtThePageFootWaitsForItsFormula()
{
    const PageSetup setup = letter();
    // (A formula not drawn before in this run.)
    const QString text = QStringLiteral("Text[^1].\n\n[^1]: A note with $q_{%1} + 1$ in it.\n").arg(QDateTime::currentMSecsSinceEpoch() % 100000);
    MarkdownSource::Options options = markdownOptions();
    options.footnotesAtPageBottom = true;
    MarkdownSource source(text, options);
    source.paginate(setup.contentRect().size());
    QVERIFY(source.pageCount() >= 1);
    QVERIFY(source.isPending());
    QCOMPARE(source.mathDrawing(), 1);
    for (int tries = 0; source.mathDrawing() > 0 && tries < 20; ++tries) {
        math::waitForSettled();
        source.picturesArrived();
        source.paginate(setup.contentRect().size());
    }
    QCOMPARE(source.mathDrawing(), 0);
    QVERIFY(!source.isPending());
}

void TestPrinting::equationNumbers()
{
    const PageSetup setup = letter();
    const QString text = QStringLiteral("Text.\n\n$$\na^2 + b^2 = c^2\n$$\n\nMore.\n\n$$\n\\sum_{i=1}^{n} i = \\frac{n(n+1)}{2}\n$$\n");
    const auto render = [&](bool numbers, QList<QRect> *rows) {
        MarkdownSource::Options options = markdownOptions();
        options.numberEquations = numbers;
        MarkdownSource source(text, options);
        source.paginate(setup.contentRect().size());
        while (source.mathDrawing() > 0) {
            math::waitForSettled();
            source.picturesArrived();
            source.paginate(setup.contentRect().size());
        }
        rows->clear();
        for (const MarkdownSource::Placed &p : source.pageContents(0)) {
            if (p.firstLine == 2 || p.firstLine == 8)
                rows->append(placedRect(p, setup, 2));
        }
        return renderPage(setup, DocumentInfo(), source, 0, 612 * 2);
    };
    QList<QRect> rows;
    const QImage plain = render(false, &rows);
    QCOMPARE(rows.size(), 2);
    // At the right of the column: nothing, or "(1)" and "(2)".
    for (const QRect &row : std::as_const(rows))
        QVERIFY(!hasInk(plain, QRect(row.right() - 50, row.top(), 50, row.height())));
    const QImage numbered = render(true, &rows);
    for (const QRect &row : std::as_const(rows)) {
        QVERIFY(hasInk(numbered, QRect(row.right() - 50, row.top(), 50, row.height())));
        // The equation itself stays in the middle.
        QVERIFY(hasInk(numbered, QRect(row.center().x() - 20, row.top(), 40, row.height())));
    }
}

void TestPrinting::pageBreaks()
{
    const QSizeF size = letter().contentRect().size();
    const QString text = QStringLiteral("# One\n\nFirst part.\n\n---\n\nSecond part.\n\n# Two\n\nThird part.\n");
    const auto pages = [&](bool headings, bool rules) {
        MarkdownSource::Options options = markdownOptions();
        options.breakBeforeTopHeading = headings;
        options.breakAtRules = rules;
        MarkdownSource source(text, options);
        source.paginate(size);
        QList<QList<int>> lines; // The first line of each block, page by page.
        for (int page = 0; page < source.pageCount(); ++page) {
            QList<int> blocks;
            for (const MarkdownSource::Placed &p : source.pageContents(page))
                blocks.append(p.firstLine);
            lines.append(blocks);
        }
        return lines;
    };
    QCOMPARE(pages(false, false), QList<QList<int>>({{0, 2, 4, 6, 8, 10}}));
    // A new page before "# Two" (not before the first heading: no blank page).
    QCOMPARE(pages(true, false), QList<QList<int>>({{0, 2, 4, 6}, {8, 10}}));
    // A new page at the rule, which is not printed.
    QCOMPARE(pages(false, true), QList<QList<int>>({{0, 2}, {6, 8, 10}}));
    QCOMPARE(pages(true, true), QList<QList<int>>({{0, 2}, {6}, {8, 10}}));
    // Changing only the breaks lays the same blocks out again.
    MarkdownSource::Options options = markdownOptions();
    MarkdownSource source(text, options);
    source.paginate(size);
    const int rendered = source.renderCount();
    options.breakBeforeTopHeading = true;
    source.setOptions(options);
    source.paginate(size);
    QCOMPARE(source.pageCount(), 2);
    QCOMPARE(source.renderCount(), rendered);
}

void TestPrinting::frontMatterAndTaskBoxes()
{
    const QSizeF size = letter().contentRect().size();
    const QString text = QStringLiteral("---\ntitle: Field notes\nauthor: Sam\n---\n\n- [ ] open task\n- [x] done task\n");
    const auto texts = [&](FrontMatter front, bool boxes) {
        MarkdownSource::Options options = markdownOptions();
        options.frontMatter = front;
        options.taskBoxes = boxes;
        MarkdownSource source(text, options);
        source.paginate(size);
        return source.renderedTexts().join(u'|');
    };
    // As the Visual view shows it (Preferences: a table by default, or code).
    QVERIFY(texts(FrontMatter::Visual, true).contains(QStringLiteral("Field notes")));
    QVERIFY(!texts(FrontMatter::Visual, true).contains(QStringLiteral("---")));
    Settings::instance().setValue(key::frontMatter, QStringLiteral("code"));
    QVERIFY(texts(FrontMatter::Visual, true).contains(QStringLiteral("---")));
    QVERIFY(!texts(FrontMatter::Table, true).contains(QStringLiteral("---")));
    QVERIFY(texts(FrontMatter::Table, true).contains(QStringLiteral("Sam")));
    Settings::instance().reset(key::frontMatter);
    const QString hidden = texts(FrontMatter::Hide, true);
    QVERIFY2(!hidden.contains(QStringLiteral("Field notes")), qPrintable(hidden));
    QVERIFY(hidden.contains(QStringLiteral("open task")));
    // Task boxes: ticks shown, or the items' text only.
    QVERIFY(hidden.contains(QChar(0x2610)) && hidden.contains(QChar(0x2611)));
    const QString noBoxes = texts(FrontMatter::Hide, false);
    QVERIFY2(!noBoxes.contains(QChar(0x2610)) && !noBoxes.contains(QChar(0x2611)), qPrintable(noBoxes));
    QVERIFY(noBoxes.contains(QStringLiteral("open task")) && noBoxes.contains(QStringLiteral("done task")));
}

void TestPrinting::textSizes()
{
    const QSizeF size = letter().contentRect().size();
    const QString text = QStringLiteral("# A heading\n\nBody text.\n\n```\ncode\n```\n\n| A | B |\n|---|---|\n| 1 | 2 |\n");
    const auto heights = [&](const TextSizes &sizes) {
        MarkdownSource::Options options = markdownOptions();
        options.sizes = sizes;
        MarkdownSource source(text, options);
        source.paginate(size);
        QList<qreal> result;
        for (const MarkdownSource::Placed &p : source.pageContents(0))
            result.append(p.height);
        return result; // Heading, paragraph, code, table
    };
    const TextSizes visual;
    const QList<qreal> base = heights(visual);
    QCOMPARE(base.size(), 4);
    // Today's sizes, set out in points: the same pages.
    TextSizes same = visual.resolved();
    QCOMPARE(same.body, TextSizes::visualBody());
    QCOMPARE(heights(same), base);
    // A larger body: everything larger with it.
    TextSizes larger;
    larger.body = TextSizes::visualBody() * 1.5;
    const QList<qreal> grown = heights(larger);
    for (int i = 0; i < 4; ++i)
        QVERIFY2(grown[i] > base[i], qPrintable(QStringLiteral("%1: %2 %3").arg(i).arg(grown[i]).arg(base[i])));
    // Not scaled: each as set.
    TextSizes own = visual.resolved();
    own.scale = false;
    own.heading1 = 36;
    own.code = 16;
    own.table = 15;
    const QList<qreal> set = heights(own);
    QVERIFY(set[0] > base[0] + 10);
    QCOMPARE(set[1], base[1]);
    QVERIFY(set[2] > base[2] + 3);
    QVERIFY(set[3] > base[3] + 3);
    // Scaled, they follow the body's in the Visual view's proportions.
    TextSizes scaled;
    scaled.body = 10;
    const TextSizes r = scaled.resolved();
    QCOMPARE(r.heading1, 15.5); // (As the Visual view sizes a level 1 heading: 1.55 times.)
    QCOMPARE(r.footnote, 9.0);
    QCOMPARE(r.headerFooter, 8 * 10 / TextSizes::visualBody());
    QCOMPARE(r.smallestTable, 7.0); // Never scaled.

    // The header and footer's size.
    PageSetup setup = letter();
    setup.header = Header::FileName;
    DocumentInfo info;
    info.name = QStringLiteral("notes.md");
    PlainTextSource blank(QString(), textOptions());
    blank.paginate(setup.contentRect().size());
    const auto headerInk = [&](qreal points) {
        setup.headerPoints = points;
        const QImage page = renderPage(setup, info, blank, 0, 612);
        int top = -1;
        for (int y = 0; y < 72 && top < 0; ++y) {
            if (hasInk(page, QRect(72, y, 200, 1)))
                top = y;
        }
        return top;
    };
    QVERIFY(headerInk(16) < headerInk(8));
}

// The header and footer print in the bundled font, not the system's UI font,
// so pages print the same on every system.
void TestPrinting::headerAndFooterIgnoreTheUiFont()
{
    PageSetup setup = letter();
    setup.header = Header::FileName;
    setup.footer = Footer::PageOfTotal;
    DocumentInfo info;
    info.name = QStringLiteral("notes.md");
    PlainTextSource blank(QString(), textOptions());
    blank.paginate(setup.contentRect().size());
    const QImage page = renderPage(setup, info, blank, 0, 612);
    const QFont before = QApplication::font();
    const auto restore = qScopeGuard([&before] { QApplication::setFont(before); });
    QFont other(QStringLiteral("DejaVu Serif"), 20);
    other.setFamilies({QStringLiteral("DejaVu Serif")});
    QApplication::setFont(other);
    QCOMPARE(renderPage(setup, info, blank, 0, 612), page);
}

void TestPrinting::textSizesInTheWindow()
{
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Title\n\nText.\n"))));
    auto *body = dialog->findChild<QComboBox *>(QStringLiteral("bodySize"));
    auto *scale = dialog->findChild<QAbstractButton *>(QStringLiteral("scaleSizes"));
    auto *heading = dialog->findChild<QComboBox *>(QStringLiteral("heading1Size"));
    auto *smallest = dialog->findChild<QComboBox *>(QStringLiteral("smallestTableSize"));
    QVERIFY(body && scale && heading && smallest);
    QVERIFY(scale->isChecked());
    // Scaling: greyed, showing the sizes they take.
    QVERIFY(!heading->isEnabled());
    body->setCurrentIndex(body->findData(10.0));
    QCOMPARE(heading->currentData().toDouble(), 15.5);
    QCOMPARE(smallest->currentData().toDouble(), 7.0);
    QCOMPARE(dialog->settings().sizes.body, 10.0);
    QCOMPARE(dialog->pageSetup().headerPoints, 8 * 10 / TextSizes::visualBody());
    // Each as set.
    scale->setChecked(false);
    QVERIFY(heading->isEnabled());
    heading->setCurrentIndex(heading->findData(24.0));
    const PrintSettings s = dialog->settings();
    QVERIFY(!s.sizes.scale);
    QCOMPARE(s.sizes.heading1, 24.0);
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QCOMPARE(markdown->options().sizes.heading1, 24.0);
    // Other sizes: shown on demand.
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QWidget *others = dialog->findChild<QWidget *>(QStringLiteral("otherSizes"));
    QVERIFY(!others->isVisible());
    dialog->findChild<QToolButton *>(QStringLiteral("otherSizesButton"))->click();
    QVERIFY(others->isVisible());
    // The figure choices: mentions only of numbered figures.
    QVERIFY(dialog->findChild<QWidget *>(QStringLiteral("numberFigures"))->isEnabled());
    QCOMPARE(dialog->findChild<QWidget *>(QStringLiteral("mentionMoved"))->isEnabled(),
             dialog->settings().numberFigures);
    // Source text: no text sizes, nor the other tabs.
    auto *mode = dialog->findChild<QComboBox *>(QStringLiteral("markdownMode"));
    mode->setCurrentIndex(mode->findData(QStringLiteral("source")));
    QVERIFY(!dialog->findChild<QWidget *>(QStringLiteral("sizesSection"))->isVisible());
    QVERIFY(!dialog->findChild<QTabWidget *>()->isTabEnabled(2));
    QCOMPARE(dialog->pageSetup().headerPoints, 8.0);
    dialog.reset();
}

void TestPrinting::settingsFileRoundTrip()
{
    PrintSettings s;
    s.range = QStringLiteral("custom");
    s.customPages = QStringLiteral("2-3");
    s.paper = QStringLiteral("A4");
    s.orientation = QStringLiteral("landscape");
    s.header = QStringLiteral("fileName");
    s.columns = 2;
    s.linkAddresses = LinkAddresses::Footnotes;
    s.numberFigures = true;
    s.captions = Captions::None;
    s.sizes.body = 12;
    s.sizes.scale = false;
    s.sizes.heading1 = 20;
    s.sizes.code = 9;
    s.sizes.smallestTable = 6;
    s.codeLines = CodeLines::Cut;
    s.codeLineNumbers = true;
    s.codeColors = false;
    s.codeShading = false;
    s.numberEquations = true;
    s.breakBeforeTopHeading = true;
    s.breakAtRules = true;
    s.avoidSingleLines = false;
    s.fitPages = false;
    s.footnotes = FootnotePlace::PageBottom;
    s.frontMatter = FrontMatter::Hide;
    s.taskBoxes = false;
    s.items = QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("figure:profile.png")},
                                     {QStringLiteral("width"), 25}}};
    const QJsonObject json = s.toJson();
    QCOMPARE(json.value(QStringLiteral("format")).toString(), QStringLiteral("visual-notepad-print-settings"));
    QCOMPARE(json.value(QStringLiteral("version")).toInt(), 1);
    QCOMPARE(PrintSettings::fromJson(json), std::optional<PrintSettings>(s));
    // Not print settings: refused.
    QString error;
    QVERIFY(!PrintSettings::fromJson(QJsonObject{{QStringLiteral("version"), 1}}, &error));
    QVERIFY(!error.isEmpty());
    // Unknown values keep their defaults; unknown keys and newer versions load.
    QJsonObject odd = json;
    odd.insert(QStringLiteral("version"), 7);
    odd.insert(QStringLiteral("somethingNew"), true);
    QJsonObject code = odd.value(QStringLiteral("code")).toObject();
    code.insert(QStringLiteral("longLines"), QStringLiteral("spiral"));
    odd.insert(QStringLiteral("code"), code);
    const std::optional<PrintSettings> read = PrintSettings::fromJson(odd);
    QVERIFY(read);
    QCOMPARE(read->codeLines, CodeLines::Wrap);
    QCOMPARE(read->columns, 2);

    // Files beside the document, newest first.
    QTemporaryDir dir;
    const QString document = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    QCOMPARE(settingsFilePath(document, 0), QDir(dir.path()).filePath(QStringLiteral("notes.md.v0.vnprint")));
    QCOMPARE(nextSettingsVersion(document), 0);
    QVERIFY(writeSettingsFile(settingsFilePath(document, 0), PrintSettings()));
    QVERIFY(writeSettingsFile(settingsFilePath(document, 2), s));
    QVERIFY(writeSettingsFile(settingsFilePath(document, 10), PrintSettings()));
    QVERIFY(writeSettingsFile(QDir(dir.path()).filePath(QStringLiteral("other.md.v5.vnprint")), s));
    QVERIFY(writeSettingsFile(QDir(dir.path()).filePath(QStringLiteral("notes.md.vx.vnprint")), s));
    const QList<SettingsFile> files = settingsFiles(document);
    QCOMPARE(files.size(), 3);
    QCOMPARE(files[0].version, 10);
    QCOMPARE(files[1].version, 2);
    QCOMPARE(files[2].version, 0);
    QCOMPARE(nextSettingsVersion(document), 11);
    QCOMPARE(readSettingsFile(files[1].path), std::optional<PrintSettings>(s));
    // Readable JSON.
    QFile file(files[1].path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject onDisk = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(onDisk.value(QStringLiteral("code")).toObject().value(QStringLiteral("longLines")).toString(),
             QStringLiteral("cut"));
    // Not JSON: refused, with a reason.
    QFile junk(QDir(dir.path()).filePath(QStringLiteral("junk.vnprint")));
    QVERIFY(junk.open(QIODevice::WriteOnly));
    junk.write("not json");
    junk.close();
    QVERIFY(!readSettingsFile(junk.fileName(), &error));
    QVERIFY(!error.isEmpty());
}

void TestPrinting::startFromSettingsFiles()
{
    QTemporaryDir dir;
    const QString path = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    const PrintDocument document = markdownDocument(QStringLiteral("# Notes\n\nText.\n"), path);
    // No files yet: from the last choices used, Defaults.
    TestDialog dialog(openDialog(document));
    auto *start = dialog->findChild<QComboBox *>(QStringLiteral("startFrom"));
    QVERIFY(start);
    QCOMPARE(start->currentText(), QStringLiteral("Defaults"));
    QCOMPARE(dialog->startedFrom(), QString());
    dialog.reset();

    PrintSettings v0;
    v0.paper = QStringLiteral("Letter");
    v0.columns = 2;
    PrintSettings v1 = v0;
    v1.columns = 1;
    v1.codeLineNumbers = true;
    v1.items = QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("table:1")}}};
    QVERIFY(writeSettingsFile(settingsFilePath(path, 0), v0));
    QVERIFY(writeSettingsFile(settingsFilePath(path, 1), v1));
    dialog.reset(openDialog(document));
    start = dialog->findChild<QComboBox *>(QStringLiteral("startFrom"));
    // v1 (newest), v0, Defaults, a separator, Open Settings File….
    QCOMPARE(start->count(), 5);
    QCOMPARE(start->itemText(0), QStringLiteral("v1 (newest)"));
    QCOMPARE(start->itemText(1), QStringLiteral("v0"));
    QCOMPARE(start->itemText(2), QStringLiteral("Defaults"));
    QCOMPARE(start->itemText(4), QStringLiteral("Open Settings File…"));
    QCOMPARE(start->itemData(0, Qt::ToolTipRole).toString(), plainToolTip(QStringLiteral("notes.md.v1.vnprint"), 4096));
    QCOMPARE(start->itemData(1, Qt::ToolTipRole).toString(), plainToolTip(QStringLiteral("notes.md.v0.vnprint"), 4096));
    // The newest is shown.
    QCOMPARE(start->currentIndex(), 0);
    QCOMPARE(dialog->startedFrom(), settingsFilePath(path, 1));
    QVERIFY(dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->isChecked());
    QCOMPARE(dialog->settings().items, v1.items); // (Kept for the per-figure settings.)
    QVERIFY(dialog->saveSettingsIfChanged()); // Nothing changed: nothing asked.
    // v0.
    start->setCurrentIndex(1);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("columns"))->currentData().toInt(), 2);
    QVERIFY(!dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->isChecked());
    QCOMPARE(dialog->startedFrom(), settingsFilePath(path, 0));
    // Defaults: the last used.
    Settings::instance().setValue(key::printColumns, 1);
    start->setCurrentIndex(2);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("columns"))->currentData().toInt(), 1);
    QCOMPARE(dialog->startedFrom(), QString());
    // Any file (renamed, elsewhere).
    QTemporaryDir other;
    const QString renamed = QDir(other.path()).filePath(QStringLiteral("for the report.vnprint"));
    PrintSettings report;
    report.orientation = QStringLiteral("landscape");
    report.breakAtRules = true;
    QVERIFY(writeSettingsFile(renamed, report));
    QVERIFY(dialog->openSettingsFile(renamed));
    QCOMPARE(start->currentText(), QStringLiteral("for the report.vnprint"));
    QCOMPARE(dialog->startedFrom(), renamed);
    QCOMPARE(dialog->pageSetup().orientation, QPageLayout::Landscape);
    QVERIFY(dialog->findChild<QAbstractButton *>(QStringLiteral("breakAtRules"))->isChecked());
    // One that is not print settings: said so, nothing changes.
    QFile junk(QDir(other.path()).filePath(QStringLiteral("junk.vnprint")));
    QVERIFY(junk.open(QIODevice::WriteOnly));
    junk.write("{}");
    junk.close();
    QString text;
    answerBoxWith(dialog, QStringLiteral("OK"), &text);
    QVERIFY(!dialog->openSettingsFile(junk.fileName()));
    QVERIFY(text.contains(QStringLiteral("junk.vnprint")));
    QCOMPARE(dialog->startedFrom(), renamed);
    dialog.reset();

    // An untitled document has no files.
    dialog.reset(openDialog(markdownDocument(QStringLiteral("# Notes\n"))));
    QVERIFY(!dialog->findChild<QComboBox *>(QStringLiteral("startFrom")));
    QVERIFY(!dialog->savesSettingsFiles());
    dialog->findChild<QComboBox *>(QStringLiteral("columns"))->setCurrentIndex(1);
    QVERIFY(!boxShows(0) && dialog->saveSettingsIfChanged());
    dialog.reset();
}

// A settings file's name (the document's name in it) is shown as it is, not
// as HTML: in the Start From tooltips and when the file cannot be read.
void TestPrinting::settingsFileNamesShowAsText()
{
#ifdef Q_OS_WIN
    QSKIP("Windows file names cannot hold < or >.");
#else
    // As a tooltip shows it: as HTML if it may be.
    const auto shown = [](const QString &tip) {
        QTextDocument document;
        if (Qt::mightBeRichText(tip))
            document.setHtml(tip);
        else
            document.setPlainText(tip);
        return document.toPlainText();
    };
    QTemporaryDir dir;
    const QString name = QStringLiteral("<img src=\"tip.png\">.md");
    const QString path = QDir(dir.path()).filePath(name);
    const PrintDocument document = markdownDocument(QStringLiteral("# Notes\n\nText.\n"), path);
    QVERIFY(writeSettingsFile(settingsFilePath(path, 0), PrintSettings()));
    QVERIFY(writeSettingsFile(settingsFilePath(path, 1), PrintSettings()));
    TestDialog dialog(openDialog(document));
    auto *start = dialog->findChild<QComboBox *>(QStringLiteral("startFrom"));
    QVERIFY(start);
    QCOMPARE(start->count(), 5);
    QCOMPARE(shown(start->itemData(0, Qt::ToolTipRole).toString()), name + QStringLiteral(".v1.vnprint"));
    QCOMPARE(shown(start->itemData(1, Qt::ToolTipRole).toString()), name + QStringLiteral(".v0.vnprint"));
    // v0 spoilt since: said so, in plain text.
    QFile spoilt(settingsFilePath(path, 0));
    QVERIFY(spoilt.open(QIODevice::WriteOnly | QIODevice::Truncate));
    spoilt.write("not json");
    spoilt.close();
    QString text;
    Qt::TextFormat format = Qt::AutoText;
    answerBoxWith(dialog, QStringLiteral("OK"), &text, nullptr, {}, &format);
    start->setCurrentIndex(1);
    QTRY_VERIFY(text.contains(name + QStringLiteral(".v0.vnprint")));
    QCOMPARE(format, Qt::PlainText);
    // One opened from elsewhere: its path in the tooltip.
    QTemporaryDir other;
    const QString elsewhere = QDir(other.path()).filePath(QStringLiteral("<img src=tip.png>report.vnprint"));
    QVERIFY(writeSettingsFile(elsewhere, PrintSettings()));
    QVERIFY(dialog->openSettingsFile(elsewhere));
    QCOMPARE(start->currentText(), QStringLiteral("<img src=tip.png>report.vnprint"));
    QCOMPARE(shown(start->itemData(start->currentIndex(), Qt::ToolTipRole).toString()), QDir::toNativeSeparators(elsewhere));
    // And one that cannot be read.
    QFile junk(QDir(other.path()).filePath(QStringLiteral("<img src=tip.png>junk.vnprint")));
    QVERIFY(junk.open(QIODevice::WriteOnly));
    junk.write("{}");
    junk.close();
    text.clear();
    format = Qt::AutoText;
    answerBoxWith(dialog, QStringLiteral("OK"), &text, nullptr, {}, &format);
    QVERIFY(!dialog->openSettingsFile(junk.fileName()));
    QVERIFY(text.contains(QStringLiteral("<img src=tip.png>junk.vnprint")));
    QCOMPARE(format, Qt::PlainText);
#endif
}

void TestPrinting::askToSaveSettings()
{
    QTemporaryDir dir;
    const QString path = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Notes\n\nText.\n"), path)));
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    // A change from what it started from.
    auto *margins = dialog->findChild<QComboBox *>(QStringLiteral("margins"));
    margins->setCurrentIndex(margins->findData(QStringLiteral("narrow")));
    QString text;
    QString detail;
    answerBoxWith(dialog, QStringLiteral("Don't Save"), &text, &detail);
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(text, QStringLiteral("Save these print settings?"));
    QCOMPARE(detail, QStringLiteral("As notes.md.v0.vnprint"));
    QVERIFY(settingsFiles(path).isEmpty());
    // Cancel: nothing printed, nothing saved.
    answerBoxWith(dialog, QStringLiteral("Cancel"));
    QVERIFY(!dialog->saveSettingsIfChanged());
    QVERIFY(settingsFiles(path).isEmpty());
    // Save: as the next version, which the window now starts from.
    auto *columns = dialog->findChild<QComboBox *>(QStringLiteral("columns"));
    columns->setCurrentIndex(columns->findData(2));
    answerBoxWith(dialog, QStringLiteral("Save"));
    QVERIFY(dialog->saveSettingsIfChanged());
    const QString v0 = settingsFilePath(path, 0);
    QVERIFY(QFileInfo::exists(v0));
    QCOMPARE(readSettingsFile(v0)->columns, 2);
    QCOMPARE(dialog->startedFrom(), v0);
    auto *start = dialog->findChild<QComboBox *>(QStringLiteral("startFrom"));
    QCOMPARE(start->currentText(), QStringLiteral("v0 (newest)"));
    // Unchanged since: nothing asked.
    QVERIFY(!boxShows(0));
    QVERIFY(dialog->saveSettingsIfChanged());
    // Changed again: over the file it started from, or as the next version.
    auto *numbers = dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"));
    numbers->setChecked(true);
    answerBoxWith(dialog, QStringLiteral("Save"), nullptr, &detail);
    QString replaceText;
    QString replaceDetail;
    QTimer::singleShot(400, dialog, [&] { answerBoxWith(dialog, QStringLiteral("Save as v1"), &replaceText, &replaceDetail); });
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(detail, QStringLiteral("As notes.md.v0.vnprint"));
    QCOMPARE(replaceText, QStringLiteral("notes.md.v0.vnprint already exists."));
    QCOMPARE(replaceDetail, QStringLiteral("Replace it?"));
    QVERIFY(!readSettingsFile(v0)->codeLineNumbers); // Kept as it was.
    const QString v1 = settingsFilePath(path, 1);
    QVERIFY(readSettingsFile(v1)->codeLineNumbers);
    QCOMPARE(dialog->startedFrom(), v1);
    QCOMPARE(start->itemText(0), QStringLiteral("v1 (newest)"));
    // Replace.
    columns->setCurrentIndex(columns->findData(1));
    answerBoxWith(dialog, QStringLiteral("Save"));
    QTimer::singleShot(400, dialog, [&] { answerBoxWith(dialog, QStringLiteral("Replace")); });
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(readSettingsFile(v1)->columns, 1);
    QCOMPARE(settingsFiles(path).size(), 2);
    // Cancel at the second question: nothing written, nothing printed.
    columns->setCurrentIndex(columns->findData(2));
    answerBoxWith(dialog, QStringLiteral("Save"));
    QTimer::singleShot(400, dialog, [&] { answerBoxWith(dialog, QStringLiteral("Cancel")); });
    QVERIFY(!dialog->saveSettingsIfChanged());
    QCOMPARE(readSettingsFile(v1)->columns, 1);
    // Save as PDF asks first; Cancel there opens no file window.
    answerBoxWith(dialog, QStringLiteral("Cancel"), &text);
    dialog->findChild<QPushButton *>(QStringLiteral("pdf"))->click();
    QCOMPARE(text, QStringLiteral("Save these print settings?"));
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(dialog->isVisible());
    dialog.reset();
}

// Settings files are only ever written as the document's own versions, and
// a new version never replaces a file: not one a pattern in the document's
// name hid, not another document's file the window started from.
void TestPrinting::settingsFilesStayTheDocuments()
{
    QTemporaryDir dir;
    // Brackets in the name are not a pattern.
    const QString draft = QDir(dir.path()).filePath(QStringLiteral("[draft].md"));
    PrintSettings two;
    two.columns = 2;
    QVERIFY(writeSettingsFile(settingsFilePath(draft, 0), two));
    QVERIFY(writeSettingsFile(QDir(dir.path()).filePath(QStringLiteral("d.md.v4.vnprint")), two));
    QCOMPARE(settingsFiles(draft).size(), 1);
    QCOMPARE(nextSettingsVersion(draft), 1);
    // A new version is not written over a file that is there.
    QString error;
    QVERIFY(!writeNewSettingsFile(settingsFilePath(draft, 0), PrintSettings(), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(readSettingsFile(settingsFilePath(draft, 0))->columns, 2);
    QVERIFY(writeNewSettingsFile(settingsFilePath(draft, 1), PrintSettings()));
    QCOMPARE(readSettingsFile(settingsFilePath(draft, 1))->columns, 1);
    // A hidden document's files are hidden too: found all the same.
    const QString hidden = QDir(dir.path()).filePath(QStringLiteral(".notes.md"));
    QVERIFY(writeSettingsFile(settingsFilePath(hidden, 0), two));
    QVERIFY(writeSettingsFile(settingsFilePath(hidden, 1), two));
    QCOMPARE(settingsFiles(hidden).size(), 2);
    QCOMPARE(nextSettingsVersion(hidden), 2);

    // Started from another document's file: saved as this one's next version.
    const QString a = QDir(dir.path()).filePath(QStringLiteral("a.md"));
    const QString b = QDir(dir.path()).filePath(QStringLiteral("b.md"));
    QVERIFY(writeSettingsFile(settingsFilePath(b, 0), two));
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# A\n\nText.\n"), a)));
    QVERIFY(dialog->openSettingsFile(settingsFilePath(b, 0)));
    dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->setChecked(true);
    QString text;
    QString detail;
    answerBoxWith(dialog, QStringLiteral("Save"), &text, &detail);
    QString replace; // (Not asked: no file to replace.)
    QTimer::singleShot(400, dialog, [&] { answerBoxWith(dialog, QStringLiteral("Replace"), &replace); });
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(replace, QString());
    QCOMPARE(detail, QStringLiteral("As a.md.v0.vnprint"));
    QVERIFY(!readSettingsFile(settingsFilePath(b, 0))->codeLineNumbers);
    QVERIFY(readSettingsFile(settingsFilePath(a, 0))->codeLineNumbers);
    QCOMPARE(dialog->startedFrom(), settingsFilePath(a, 0));
    dialog.reset();

    // One of this document's names, but a link to another document's file:
    // that file is not replaced through it; a new version is saved.
    const QString c = QDir(dir.path()).filePath(QStringLiteral("c.md"));
    if (!makeSymLink(settingsFilePath(b, 0), settingsFilePath(c, 0)))
        QSKIP("No symbolic links here (Windows without the right to make them).");
    dialog.reset(openDialog(markdownDocument(QStringLiteral("# C\n\nText.\n"), c)));
    QCOMPARE(dialog->startedFrom(), settingsFilePath(c, 0)); // (Read through it.)
    dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->setChecked(true);
    detail.clear();
    answerBoxWith(dialog, QStringLiteral("Save"), &text, &detail);
    replace.clear();
    QTimer::singleShot(400, dialog, [&] { answerBoxWith(dialog, QStringLiteral("Replace"), &replace); });
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(replace, QString());
    QCOMPARE(detail, QStringLiteral("As c.md.v1.vnprint"));
    QVERIFY(QFileInfo(settingsFilePath(c, 0)).isSymLink());
    QVERIFY(!readSettingsFile(settingsFilePath(b, 0))->codeLineNumbers);
    QVERIFY(readSettingsFile(settingsFilePath(c, 1))->codeLineNumbers);
    // Nor written through by anything else.
    QVERIFY(!writeSettingsFile(settingsFilePath(c, 0), PrintSettings(), &error));
    QCOMPARE(readSettingsFile(settingsFilePath(b, 0))->columns, 2);
    dialog.reset();
}

// Only a file of print settings is read: not a FIFO beside the document
// (or a link to one), which would block the window until something wrote
// to it, nor a huge file or one of absurd sizes inside.
void TestPrinting::settingsFilesAreReadSafely()
{
    QTemporaryDir dir;
    const QString document = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    const QString notSettings = QStringLiteral("It is not a Visual Notepad print settings file.");
    QString error;
    // Huge (a gigabyte, sparse): refused without reading it.
    const QString huge = settingsFilePath(document, 0);
    {
        QFile file(huge);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(qint64(1) << 30));
    }
    ThreadCpuTimer timer; // (This thread's processor time, reading included: a busy machine does not stretch it.)
    QVERIFY(!readSettingsFile(huge, &error));
    QCOMPARE(error, notSettings);
    QVERIFY2(timer.elapsed() < 100, qPrintable(QString::number(timer.elapsed())));
    QVERIFY(QFile::remove(huge));
    // Too many items: not print settings (written by hand: the app never
    // writes such a file, settingsTooLargeAreNotSaved).
    PrintSettings many;
    for (qsizetype i = 0; i <= PrintSettings::mostItems; ++i)
        many.items.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("table:%1").arg(i)}});
    {
        QFile file(settingsFilePath(document, 1));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(many.toJson()).toJson());
    }
    QVERIFY(!readSettingsFile(settingsFilePath(document, 1), &error));
    QCOMPARE(error, notSettings);
    many.items.removeLast();
    QVERIFY(writeSettingsFile(settingsFilePath(document, 1), many));
    QCOMPARE(readSettingsFile(settingsFilePath(document, 1))->items.size(), PrintSettings::mostItems);
    // Texts far too long keep their defaults.
    PrintSettings wordy;
    wordy.customPages = QString(5000, u'1');
    wordy.header = QString(5000, u'h');
    wordy.items = QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("figure:a.png")},
                                         {QStringLiteral("caption"), QString(20000, u'c')}}};
    QVERIFY(writeSettingsFile(settingsFilePath(document, 2), wordy));
    const std::optional<PrintSettings> read = readSettingsFile(settingsFilePath(document, 2));
    QVERIFY(read);
    QCOMPARE(read->customPages, PrintSettings().customPages);
    QCOMPARE(read->header, PrintSettings().header);
    QCOMPARE(read->itemChoices().size(), 1);
    QVERIFY(!read->itemChoices().constFirst().caption);
#ifdef Q_OS_UNIX
    // A FIFO, and a link to one, named as the document's newest files.
    const QString fifo = settingsFilePath(document, 5);
    QCOMPARE(mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
    const QString link = settingsFilePath(document, 6);
    QVERIFY(makeSymLink(fifo, link));
    for (const QString &path : {fifo, link}) {
        std::atomic<bool> done = false;
        std::optional<PrintSettings> got;
        QString why;
        std::thread reader([&] {
            got = readSettingsFile(path, &why);
            done = true;
        });
        QElapsedTimer waited;
        waited.start();
        while (!done && waited.elapsed() < 3000)
            QThread::msleep(10);
        const bool blocked = !done;
        if (blocked) { // A writer that writes nothing lets it go on.
            const int writer = ::open(QFile::encodeName(fifo).constData(), O_WRONLY | O_NONBLOCK);
            if (writer >= 0)
                ::close(writer);
        }
        reader.join();
        QVERIFY2(!blocked, qPrintable(path + QStringLiteral(": reading it blocked")));
        QVERIFY(!got);
        QCOMPARE(why, notSettings);
    }
    // The window starts from the last choices used, without waiting.
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Notes\n"), document)));
    QCOMPARE(dialog->startedFrom(), QString());
    dialog.reset();
#endif
}

// A file a newer version of the app wrote is read, but never replaced: what
// this version does not know of it would be lost. Changes are saved as the
// document's next version.
void TestPrinting::newerSettingsFilesAreKept()
{
    QTemporaryDir dir;
    const QString path = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    const QString v0 = settingsFilePath(path, 0);
    PrintSettings two;
    two.columns = 2;
    QJsonObject newer = two.toJson();
    newer.insert(QStringLiteral("version"), PrintSettings::version + 6);
    newer.insert(QStringLiteral("somethingNew"), true);
    {
        QFile file(v0);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(newer).toJson());
    }
    const QByteArray before = fileBytes(v0);
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Notes\n\nText.\n"), path)));
    QCOMPARE(dialog->startedFrom(), v0);
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("columns"))->currentData().toInt(), 2);
    dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->setChecked(true);
    QString detail;
    answerBoxWith(dialog, QStringLiteral("Save"), nullptr, &detail);
    QString replace; // (Not asked: it is not replaced.)
    QTimer::singleShot(400, dialog, [&] { answerBoxWith(dialog, QStringLiteral("Replace"), &replace); });
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(replace, QString());
    QCOMPARE(detail, QStringLiteral("As notes.md.v1.vnprint"));
    QCOMPARE(fileBytes(v0), before);
    QVERIFY(readSettingsFile(settingsFilePath(path, 1))->codeLineNumbers);
    QCOMPARE(dialog->startedFrom(), settingsFilePath(path, 1));
    dialog.reset();
}

// Nor one that became a newer version's while the questions were open
// (another copy of the app saved it meanwhile): looked at again just
// before writing, and the changes saved as the next version instead.
void TestPrinting::newerSettingsFileWrittenMeanwhileIsKept()
{
    QTemporaryDir dir;
    const QString path = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    const QString v0 = settingsFilePath(path, 0);
    PrintSettings two;
    two.columns = 2;
    QVERIFY(writeSettingsFile(v0, two));
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Notes\n\nText.\n"), path)));
    QCOMPARE(dialog->startedFrom(), v0);
    dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->setChecked(true);
    QJsonObject newer = two.toJson();
    newer.insert(QStringLiteral("version"), PrintSettings::version + 1);
    newer.insert(QStringLiteral("somethingNew"), true);
    const QByteArray newerBytes = QJsonDocument(newer).toJson();
    QStringList asked;
    answerBoxes(dialog.get(), [&](QMessageBox *box) {
        asked.append(box->text());
        if (asked.size() == 1) {
            // The newer version's file arrives while the question is open.
            QFile file(v0);
            if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                file.write(newerBytes);
            file.close();
            buttonNamed(box, QStringLiteral("Save"))->click();
            return true;
        }
        if (QAbstractButton *replace = buttonNamed(box, QStringLiteral("Replace")))
            replace->click();
        else
            box->reject();
        return false;
    });
    QVERIFY(dialog->saveSettingsIfChanged());
    QCOMPARE(fileBytes(v0), newerBytes);
    const std::optional<PrintSettings> saved = readSettingsFile(settingsFilePath(path, 1));
    QVERIFY(saved);
    QVERIFY(saved->codeLineNumbers);
    QCOMPARE(dialog->startedFrom(), settingsFilePath(path, 1));
    dialog.reset();
}

// Settings the reader would refuse (a file over mostSettingsFileBytes, or
// over mostItems figures and tables) are not saved: the writer says why,
// and leaves what was there as it was.
void TestPrinting::settingsTooLargeAreNotSaved()
{
    QTemporaryDir dir;
    const QString document = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    // 500 captions each as long as the reader takes: some 4.5 MB in all.
    const auto captioned = [](int count) {
        PrintSettings s;
        for (int i = 0; i < count; ++i) {
            ItemChoices item;
            item.id = QStringLiteral("figure:%1.png").arg(i);
            item.caption = QString(9000, u'c');
            s.items.append(item.toJson());
        }
        return s;
    };
    const PrintSettings big = captioned(500);
    QVERIFY(QJsonDocument(big.toJson()).toJson(QJsonDocument::Indented).size() > mostSettingsFileBytes);
    const QString v0 = settingsFilePath(document, 0);
    QVERIFY(writeSettingsFile(v0, PrintSettings()));
    const QByteArray before = fileBytes(v0);
    QString error;
    QVERIFY(!writeSettingsFile(v0, big, &error));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
    QCOMPARE(fileBytes(v0), before);
    // Nor as a new file: none is left behind.
    const QString v1 = settingsFilePath(document, 1);
    error.clear();
    QVERIFY(!writeNewSettingsFile(v1, big, &error));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(v1));
    // Too many figures and tables.
    PrintSettings many;
    for (qsizetype i = 0; i <= PrintSettings::mostItems; ++i)
        many.items.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("table:%1").arg(i)}});
    QVERIFY(!writeSettingsFile(v0, many, &error));
    QCOMPARE(fileBytes(v0), before);
    // What the reader takes is saved, and reads back.
    const PrintSettings fits = captioned(400);
    QVERIFY2(writeSettingsFile(v0, fits, &error), qPrintable(error));
    const std::optional<PrintSettings> read = readSettingsFile(v0, &error);
    QVERIFY2(read, qPrintable(error));
    QCOMPARE(read->items, fits.items);
}

// Versions past six digits are found (and the next one after them); at the
// largest int there is none, and saving says so instead of failing.
void TestPrinting::settingsVersionsRunOut()
{
    QTemporaryDir dir;
    const QString path = QDir(dir.path()).filePath(QStringLiteral("notes.md"));
    const auto named = [&](const QString &version) {
        return QDir(dir.path()).filePath(QStringLiteral("notes.md.v%1.vnprint").arg(version));
    };
    QVERIFY(writeSettingsFile(named(QStringLiteral("999999")), PrintSettings()));
    QCOMPARE(nextSettingsVersion(path), 1000000);
    QVERIFY(writeNewSettingsFile(settingsFilePath(path, 1000000), PrintSettings()));
    QCOMPARE(settingsFiles(path).size(), 2);
    QCOMPARE(nextSettingsVersion(path), 1000001);
    // One past the largest int is no version.
    QVERIFY(writeSettingsFile(named(QStringLiteral("2147483648")), PrintSettings()));
    QCOMPARE(nextSettingsVersion(path), 1000001);
    // The largest: no next one.
    QVERIFY(writeSettingsFile(named(QString::number(INT_MAX)), PrintSettings()));
    QCOMPARE(settingsFiles(path).constFirst().version, INT_MAX);
    QCOMPARE(nextSettingsVersion(path), -1);
    TestDialog dialog(openDialog(markdownDocument(QStringLiteral("# Notes\n\nText.\n"), path)));
    QCOMPARE(dialog->startedFrom(), settingsFilePath(path, INT_MAX));
    auto *start = dialog->findChild<QComboBox *>(QStringLiteral("startFrom"));
    start->setCurrentIndex(start->findText(QStringLiteral("Defaults")));
    QCOMPARE(dialog->startedFrom(), QString());
    dialog->findChild<QAbstractButton *>(QStringLiteral("codeLineNumbers"))->setChecked(true);
    QString warning;
    answerBoxWith(dialog, QStringLiteral("OK"), &warning);
    QVERIFY(!dialog->saveSettingsIfChanged());
    QVERIFY2(warning.contains(QStringLiteral("every version number")), qPrintable(warning));
    QCOMPARE(settingsFiles(path).size(), 3);
    dialog.reset();
}

// Save as PDF over a link does not write the file it leads to (it may be
// another's: a link someone else put in the folder).
void TestPrinting::pdfNotWrittenThroughLink()
{
    PrintDocument document;
    document.text = numberedLines(10);
    document.info.name = QStringLiteral("report.txt");
    const QString notes = m_dir.filePath(QStringLiteral("notes.md"));
    {
        QFile file(notes);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("my notes");
    }
    // (A name of its own: other tests leave report.pdf in the folder.)
    const QString link = m_dir.filePath(QStringLiteral("linked-report.pdf"));
    QVERIFY(!QFileInfo::exists(link) && !QFileInfo(link).isSymLink());
    if (!makeSymLink(notes, link)) {
#ifdef Q_OS_WIN
        QSKIP("No symbolic links here (Windows without the right to make them).");
#else
        QFAIL("Could not make a symbolic link.");
#endif
    }
    TestDialog dialog(openDialog(document));
    QString error;
    QVERIFY(!dialog->writePdf(link, &error));
    QVERIFY2(error.contains(QStringLiteral("link")), qPrintable(error));
    QCOMPARE(fileBytes(notes), QByteArray("my notes"));
    QVERIFY(QFileInfo(link).isSymbolicLink());
    // Another name still saves.
    QVERIFY(dialog->writePdf(m_dir.filePath(QStringLiteral("linked-report2.pdf"))));
    dialog.reset();
}

// Nor through a link put there while printing waited for a picture from
// the web (seconds to minutes after the PDF's name was chosen).
void TestPrinting::pdfNotWrittenThroughLinkMadeWhileWaiting()
{
    RemoteImages::setAllowLocalHostsForTests(true);
    RemoteImages::instance().clear();
    const auto reset = qScopeGuard([] {
        RemoteImages::instance().clear();
        RemoteImages::setAllowLocalHostsForTests(false);
    });
    const QString notes = m_dir.filePath(QStringLiteral("others.md"));
    {
        QFile file(notes);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("their notes");
    }
    const QString pdf = m_dir.filePath(QStringLiteral("trip-link.pdf"));
    if (!makeSymLink(notes, m_dir.filePath(QStringLiteral("probe-link"))))
        QSKIP("No symbolic links here (Windows without the right to make them).");
    PictureServer server;
    PrintDocument document;
    document.text = QStringLiteral("# Trip\n\n![Summit](%1)\n\n").arg(server.url(QStringLiteral("/hang/summit.jpg")))
                    + sections(2);
    document.info.name = QStringLiteral("trip.md");
    document.markdown = true;
    document.remoteImages = true;
    TestDialog dialog(openDialog(document));
    dialog->setDownloadWait(300);
    dialog->show();
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QTRY_VERIFY(markdown->isComplete() && !markdown->downloading().isEmpty());
    bool linked = false;
    bool without = false;
    answerBoxes(dialog.get(), [&](QMessageBox *box) {
        // The link appears while the question waits.
        linked = makeSymLink(notes, pdf);
        without = printWithout(box);
        return false;
    });
    QString error;
    const bool written = dialog->writePdf(pdf, &error);
    QVERIFY(without);
    QVERIFY(linked);
    QCOMPARE(fileBytes(notes), QByteArray("their notes"));
    QVERIFY(!written);
    QVERIFY2(error.contains(QStringLiteral("link")), qPrintable(error));
    QVERIFY(QFileInfo(pdf).isSymbolicLink());
    // No stray temporary file is left beside it.
    QCOMPARE(QDir(m_dir.path()).entryList({QStringLiteral("trip-link*")}, QDir::System | QDir::Files),
             QStringList{QStringLiteral("trip-link.pdf")});
    dialog.reset();
}

// The system print window's Print to file (Linux) is a PDF too: never
// written through a link at its name, and else as the window chose it.
void TestPrinting::printToFileNotThroughLink()
{
    PrintDocument document;
    document.text = numberedLines(400);
    document.info.name = QStringLiteral("job.txt");
    const QString notes = m_dir.filePath(QStringLiteral("job-notes.md"));
    {
        QFile file(notes);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("my notes");
    }
    const QString link = m_dir.filePath(QStringLiteral("job-linked.pdf"));
    if (!makeSymLink(notes, link)) {
#ifdef Q_OS_WIN
        QSKIP("No symbolic links here (Windows without the right to make them).");
#else
        QFAIL("Could not make a symbolic link.");
#endif
    }
    TestDialog dialog(openDialog(document));
    QTRY_VERIFY(dialog->source().isComplete());
    const int total = dialog->source().pageCount();
    QVERIFY(total > 3);
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(link);
    printer.setPageSize(QPageSize(QPageSize::Letter));
    QString error;
    QVERIFY(!dialog->printWithSystemChoices(printer, &error));
    QVERIFY2(error.contains(QStringLiteral("link")), qPrintable(error));
    QCOMPARE(fileBytes(notes), QByteArray("my notes"));
    QVERIFY(QFileInfo(link).isSymbolicLink());

    // Another name: the pages, order and copies the window chose.
    const QString file = m_dir.filePath(QStringLiteral("job.pdf"));
    printer.setOutputFileName(file);
    printer.setPrintRange(QPrinter::PageRange);
    printer.setFromTo(2, 3);
    printer.setPageOrder(QPrinter::LastPageFirst);
    printer.setCopyCount(2);
    printer.setCollateCopies(true);
    QSignalSpy spy(dialog, &PrintDialog::pagesPrinted);
    QVERIFY2(dialog->printWithSystemChoices(printer, &error), qPrintable(error));
    QCOMPARE(spy.constLast().constFirst().value<QList<int>>(), QList<int>({2, 1, 2, 1}));
    QCOMPARE(pdfPageCount(file), 4);
    QCOMPARE(QDir(m_dir.path()).entryList({QStringLiteral("job*")}, QDir::Files | QDir::System),
             QStringList({QStringLiteral("job-linked.pdf"), QStringLiteral("job-notes.md"), QStringLiteral("job.pdf")}));
    dialog.reset();
}

// A PDF written over an old one keeps its permissions; a new one gets those
// any new file gets (not the owner-only ones of a temporary file).
void TestPrinting::pdfKeepsPermissions()
{
#ifndef Q_OS_UNIX
    QSKIP("Permissions as on Unix.");
#else
    PrintDocument document;
    document.text = numberedLines(10);
    document.info.name = QStringLiteral("perms.txt");
    TestDialog dialog(openDialog(document));
    const QString old = m_dir.filePath(QStringLiteral("perms-old.pdf"));
    {
        QFile file(old);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("old");
    }
    const QFile::Permissions shared = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
    QVERIFY(QFile::setPermissions(old, shared));
    QVERIFY(dialog->writePdf(old));
    QVERIFY(fileBytes(old).startsWith("%PDF"));
    QCOMPARE(QFileInfo(old).permissions() & ~QFile::Permissions(0x0700), shared); // (Less the "user" ones.)
    const QString probe = m_dir.filePath(QStringLiteral("perms-probe"));
    QFile made(probe);
    QVERIFY(made.open(QIODevice::WriteOnly));
    made.close();
    const QString fresh = m_dir.filePath(QStringLiteral("perms-new.pdf"));
    QVERIFY(dialog->writePdf(fresh));
    QCOMPARE(QFileInfo(fresh).permissions(), QFileInfo(probe).permissions());
    dialog.reset();
#endif
}

// A file written beside and put in place by a rename, with Qt's rename
// (Qt 6.11 and later) and with the one used with Qt 6.10.
void TestPrinting::replacingFile_data()
{
    QTest::addColumn<bool>("ownRename");
    QTest::newRow("Qt's rename") << false;
    QTest::newRow("own rename (Qt 6.10)") << true;
}

void TestPrinting::replacingFile()
{
    QFETCH(bool, ownRename);
    ReplacingFile::setOwnRenameForTests(ownRename);
    const auto reset = qScopeGuard([] { ReplacingFile::setOwnRenameForTests(false); });
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto write = [](const QString &path, const QByteArray &bytes, QString *error) {
        ReplacingFile file(path);
        if (!file.open(error))
            return false;
        file.device()->write(bytes);
        return file.commit(error);
    };
    const auto names = [&](const QString &prefix) {
        return QDir(dir.path()).entryList({prefix + u'*'}, QDir::Files | QDir::System | QDir::Hidden);
    };
    QString error;

    // A new file: written, with the permissions any new file gets.
    const QString fresh = dir.filePath(QStringLiteral("fresh.txt"));
    QVERIFY2(write(fresh, "new", &error), qPrintable(error));
    QCOMPARE(fileBytes(fresh), QByteArray("new"));
    QCOMPARE(names(QStringLiteral("fresh")), QStringList{QStringLiteral("fresh.txt")});
#ifdef Q_OS_UNIX
    const QString probe = dir.filePath(QStringLiteral("probe"));
    {
        QFile made(probe);
        QVERIFY(made.open(QIODevice::WriteOnly));
    }
    QCOMPARE(QFileInfo(fresh).permissions(), QFileInfo(probe).permissions());
#endif

    // Over an old file: replaced, keeping its permissions.
    const QString old = dir.filePath(QStringLiteral("old.txt"));
    {
        QFile file(old);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("old");
    }
#ifdef Q_OS_UNIX
    const QFile::Permissions shared = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
    QVERIFY(QFile::setPermissions(old, shared));
#endif
    QVERIFY2(write(old, "replaced", &error), qPrintable(error));
    QCOMPARE(fileBytes(old), QByteArray("replaced"));
    QCOMPARE(names(QStringLiteral("old")), QStringList{QStringLiteral("old.txt")});
#ifdef Q_OS_UNIX
    QCOMPARE(QFileInfo(old).permissions() & ~QFile::Permissions(0x0700), shared); // (Less the "user" ones.)
#endif

    // Not over a folder.
    QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("folder.txt")));
    QVERIFY(!write(dir.filePath(QStringLiteral("folder.txt")), "x", &error));
    QVERIFY(QFileInfo(dir.filePath(QStringLiteral("folder.txt"))).isDir());

    // Never through a link, there before or put there while it was written.
    const QString theirs = dir.filePath(QStringLiteral("theirs.md"));
    {
        QFile file(theirs);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("their notes");
    }
    const QString linked = dir.filePath(QStringLiteral("linked.txt"));
    if (!makeSymLink(theirs, linked)) {
#ifdef Q_OS_WIN
        QSKIP("No symbolic links here (Windows without the right to make them).");
#else
        QFAIL("Could not make a symbolic link.");
#endif
    }
    error.clear();
    QVERIFY(!write(linked, "mine", &error));
    QVERIFY2(error.contains(QStringLiteral("link")), qPrintable(error));
    QCOMPARE(fileBytes(theirs), QByteArray("their notes"));
    QVERIFY(QFileInfo(linked).isSymbolicLink());
    const QString later = dir.filePath(QStringLiteral("later.txt"));
    {
        ReplacingFile file(later);
        QVERIFY(file.open(&error));
        file.device()->write("mine");
        QVERIFY(makeSymLink(theirs, later));
        error.clear();
        QVERIFY(!file.commit(&error));
        QVERIFY2(error.contains(QStringLiteral("link")), qPrintable(error));
    }
    QCOMPARE(fileBytes(theirs), QByteArray("their notes"));
    QVERIFY(QFileInfo(later).isSymbolicLink());
    // No stray file is left beside it.
    QCOMPARE(names(QStringLiteral("later")), QStringList{QStringLiteral("later.txt")});

    // A PDF saved over an old one.
    PrintDocument document;
    document.text = numberedLines(10);
    document.info.name = QStringLiteral("replace.txt");
    TestDialog dialog(openDialog(document));
    QVERIFY2(dialog->writePdf(old, &error), qPrintable(error));
    QCOMPARE(pdfPageCount(old), 1);
    dialog.reset();
}

// The window's parent deletes it while printing waits for a diagram (the
// main window closing, say): printing stops, touching nothing of it.
void TestPrinting::printWaitWindowGone()
{
    PrintDocument document;
    document.text = QStringLiteral("# Flow\n\n") + freshDiagram();
    document.info.name = QStringLiteral("flow.md");
    document.markdown = true;
    auto *parent = new QWidget;
    QPointer<PrintDialog> dialog = new PrintDialog(document, parent);
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown && markdown->isPending());
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(m_dir.filePath(QStringLiteral("gone.pdf")));
    printer.setPageSize(QPageSize(QPageSize::Letter));
    QTimer::singleShot(0, qApp, [parent] { delete parent; });
    PrintDialog *raw = dialog;
    QVERIFY(!raw->printWithSystemChoices(printer));
    QVERIFY(!dialog);
}

// Deleted (by its parent) while the pages wait to be painted, after they
// were laid out: nothing of the window or its pages is touched after the
// wait (to a printer, to a PDF file through the system window, Save as
// PDF), and nothing is written. (Run under AddressSanitizer to see a touch.)
void TestPrinting::windowGoneWhilePagesWait()
{
    PrintDocument document;
    document.text = QStringLiteral("# Flow\n\n") + freshDiagram();
    document.info.name = QStringLiteral("flow.md");
    document.markdown = true;
    {
        // Drawn once: below, the pages are laid out at once, and the first
        // wait is the one before painting.
        TestDialog first(new PrintDialog(document));
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&first->source());
        QVERIFY(markdown);
        QTRY_VERIFY_WITH_TIMEOUT(!markdown->isPending(), 30000);
    }
    const QString file = m_dir.filePath(QStringLiteral("gone while waiting.pdf"));
    for (const QString route : {QStringLiteral("printer"), QStringLiteral("PDF file"), QStringLiteral("Save as PDF")}) {
        auto *parent = new QWidget;
        QPointer<PrintDialog> dialog = new PrintDialog(document, parent);
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
        QVERIFY2(markdown && !markdown->isPending(), qPrintable(route));
        QTimer::singleShot(0, qApp, [parent] { delete parent; });
        PrintDialog *raw = dialog;
        if (route == QStringLiteral("Save as PDF")) {
            QVERIFY2(!raw->writePdf(file), qPrintable(route));
        } else {
            // A PDF printer with no file stands for a printer.
            QPrinter printer(QPrinter::HighResolution);
            printer.setOutputFormat(QPrinter::PdfFormat);
            if (route == QStringLiteral("PDF file"))
                printer.setOutputFileName(file);
            printer.setPageSize(QPageSize(QPageSize::Letter));
            QVERIFY2(!raw->printWithSystemChoices(printer), qPrintable(route));
        }
        QVERIFY2(!dialog, qPrintable(route));
        QVERIFY2(!QFileInfo::exists(file), qPrintable(route));
    }
}

// Cancelled while the pages wait to be painted, after a page was kept for
// the printer job: the window lets the pages kept go (printPages leaves the
// source alone once a wait stops it).
void TestPrinting::cancelWhilePagesWaitLetsKeptPagesGo()
{
    PrintDocument document;
    for (int i = 0; i < 3; ++i) {
        document.text += freshDiagram() + u'\n';
        for (int j = 0; j < 8; ++j)
            document.text += paragraph(j) + QStringLiteral("\n\n");
    }
    document.info.name = QStringLiteral("flow.md");
    document.markdown = true;
    {
        // Drawn once: below, the pages are laid out at once.
        TestDialog first(new PrintDialog(document));
        const auto *markdown = dynamic_cast<const MarkdownSource *>(&first->source());
        QVERIFY(markdown);
        QTRY_VERIFY_WITH_TIMEOUT(!markdown->isPending(), 30000);
    }
    TestDialog dialog(new PrintDialog(document));
    const auto *markdown = dynamic_cast<const MarkdownSource *>(&dialog->source());
    QVERIFY(markdown && !markdown->isPending());
    // Cancel once a page is kept (while the next one is asked about).
    bool cancelled = false;
    auto *timer = new QTimer(dialog);
    timer->setInterval(0);
    connect(timer, &QTimer::timeout, dialog, [&, timer] {
        if (markdown->keptPageBytes() > 0 && !cancelled) {
            cancelled = true;
            timer->stop();
            dialog->reject();
        }
    });
    timer->start();
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat); // (No file: as a printer.)
    printer.setPageSize(QPageSize(QPageSize::Letter));
    QVERIFY(!dialog->printWithSystemChoices(printer));
    QVERIFY(cancelled);
    QCOMPARE(markdown->keptPageBytes(), 0);
}

void TestPrinting::printWindowScreenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("Set VN_SCREENSHOT_DIR to save the tabs of the Print window and its questions.");
    QVERIFY(QDir().mkpath(dir));
    QTemporaryDir files;
    makePicture(files.path(), 800, 450);
    const QString path = QDir(files.path()).filePath(QStringLiteral("notes.md"));
    PrintDocument document = markdownDocument(
        QStringLiteral("# Notes on feasibility\n\n"
                       "When the problem is feasible, set $k^*(x) = K + 1$ and keep going.\n\n"
                       "## Setup\n\n$$\n\\sum_{i=1}^{n} a_i x_i \\le b.\n$$\n\n"
                       "- [x] Items are sorted first.\n- [ ] Ties keep the input order.\n\n## Results\n\n")
            + paragraph(1, 120) + QStringLiteral("\n\n") + table(8)
            + QStringLiteral("\n```python\ndef feasible(a, x, b):\n    return sum(ai * xi for ai, xi in zip(a, x)) <= b  "
                             "# a long line, wrapped on paper\n```\n\n## Discussion\n\n![The search space](picture.png)\n\n")
            + paragraph(2, 80) + QStringLiteral("\n"),
        path);
    document.info.date = QDate::currentDate();
    PrintSettings v0;
    v0.paper = QStringLiteral("Letter");
    QVERIFY(writeSettingsFile(settingsFilePath(path, 0), v0));
    v0.codeLineNumbers = true;
    v0.numberEquations = true;
    QVERIFY(writeSettingsFile(settingsFilePath(path, 1), v0));
    TestDialog dialog(openDialog(document));
    dialog->resize(1000, 760);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QTRY_VERIFY(dialog->source().isComplete());
    auto *tabs = dialog->findChild<QTabWidget *>();
    const QStringList names = {QStringLiteral("tab1-page-and-text"), QStringLiteral("tab2-figures-and-tables"),
                               QStringLiteral("tab3-code-and-more")};
    for (int i = 0; i < 3; ++i) {
        tabs->setCurrentIndex(i);
        QTest::qWait(100);
        QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-window-%1.png").arg(names[i])));
    }
    tabs->setCurrentIndex(0);
    dialog->findChild<QToolButton *>(QStringLiteral("otherSizesButton"))->click();
    QTest::qWait(100);
    auto *scroll = tabs->widget(0)->findChild<QScrollArea *>(QStringLiteral("PrefScroll"));
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-window-tab1-text-sizes.png")));
    scroll->verticalScrollBar()->setValue(0);
    dialog->setZoom(2);
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-window-zoom-200.png")));
    dialog->setZoom(0);
    // The questions.
    dialog->findChild<QComboBox *>(QStringLiteral("columns"))->setCurrentIndex(1);
    answerBoxWith(dialog, QStringLiteral("Save"), nullptr, nullptr, dir + QStringLiteral("/print-window-ask-save.png"));
    QTimer::singleShot(400, dialog, [&] {
        answerBoxWith(dialog, QStringLiteral("Cancel"), nullptr, nullptr, dir + QStringLiteral("/print-window-ask-replace.png"));
    });
    QVERIFY(!dialog->saveSettingsIfChanged());
    dialog.reset();
    // A plain-text file: one page.
    PrintDocument text;
    text.text = numberedLines(80);
    text.info.name = QStringLiteral("lines.txt");
    dialog.reset(openDialog(text));
    dialog->resize(1000, 760);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    QTest::qWait(100);
    QVERIFY(dialog->grab().save(dir + QStringLiteral("/print-window-plain-text.png")));
    dialog.reset();
}

QTEST_MAIN(TestPrinting)
#include "test_printing.moc"
