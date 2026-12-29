// What the user sets for one document while reading or printing it, kept
// beside the document (src/layouts): the files themselves, the reading
// layouts of a document in tabs, View > Reading Layout, and the records of
// prints.
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "MainWindow.h"
#include "Session.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "layouts/LayoutFolder.h"
#include "layouts/LayoutMenu.h"
#include "layouts/PrintRecords.h"
#include "layouts/ReadingLayouts.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"

#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>

#include <memory>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace vn;
using layouts::Part;
using Mode = DocumentTab::ViewMode;

namespace {

const LayoutView scrollView{0, {}};
const LayoutView oneColumn{1, {}};
const LayoutView twoColumns{2, {}};

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool put(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QJsonObject jsonOf(const QString &path)
{
    return QJsonDocument::fromJson(bytesOf(path)).object();
}

// Every file and folder under a path, for "nothing was made".
QStringList everythingIn(const QString &path)
{
    QStringList all;
    const QStringList names = QDir(path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &name : names) {
        all << name;
        const QFileInfo info(path + u'/' + name);
        if (info.isDir() && !info.isSymLink()) {
            for (const QString &below : everythingIn(info.filePath()))
                all << name + u'/' + below;
        }
    }
    return all;
}

const QString pictureA = figures::pictureId(QStringLiteral("a.png"));
const QString pictureB = figures::pictureId(QStringLiteral("b.png"));

qreal sizeIn(const ReadingLayouts &layouts, const LayoutView &view, const QString &id, int nth = 1)
{
    return layouts.figureScales(view).value(id).value(nth, 1);
}

struct ProbeView : VisualView
{
    bool boundsOfLine(int line, qreal *top, qreal *bottom) { return lineBounds(line, top, bottom); }
    using VisualView::rowOfLine;
};

int rowAt(DocumentTab *tab, int line)
{
    return static_cast<ProbeView *>(tab->visualView())->rowOfLine(line);
}

} // namespace

class TestLayouts : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void safeFileNames_data();
    void safeFileNames();
    void filesAreWrittenWholeAndRead();
    void brokenLargeAndStrangeFilesAreLeftAlone();
    void theNewestOfAVeryLargeFolderAreRead();
    void linksAreNotFollowed_data();
    void linksAreNotFollowed();

    void picturesAreKnownByTheirAddress_data();
    void picturesAreKnownByTheirAddress();
    void picturesAreCountedInTheDocument();

    void nothingIsMadeBeforeAChange();
    void aViewShowsTheNearestLayout();
    void changingAViewMakesItsOwn();
    void theFileSaysNothingOfTheComputer();
    void whatIsNotUnderstoodIsKept();
    void sizesOfPicturesGoneAreKeptForAWhile();
    void onlyTheChangedViewIsWritten();
    void aFileReplacedByAnotherProgram();
    void aBrokenLayoutIsNotOverwritten();
    void changesAreSavedSoon();
    void namedLayouts();
    void forgettingAView();
    void aFolderThatCannotBeWritten();
    void deletingANamedLayout();
    void aLayoutThatCannotBeDeletedStays();

    void sizesComeBackInEachView();
    void theBarSizesThePictureInItsView();
    void sizesFollowPicturesInTheText();
    void aSizedPictureInJustifiedText();
    void sizedPicturesInSectionsAndNoteBoxes();
    void aDiagramFileKeepsItsSize();
    void twoTabsAndWindowsShareTheLayouts();
    void untitledIsKeptWithTheFirstSave();
    void saveAsTakesTheLayoutsAlong();
    void aNamedLayoutBringsAllBack();
    void theStatusBarSaysItOnce();
    void menuShowsTheLayouts();
    void menuKeepsRenamesAndForgets();
    void menuDeletesTheNamedLayoutInUse();
    void menuSaysWhyALayoutCannotBeDeleted();
    void menuIsGreyWhereItCannotApply();

    void printsAreRecorded();
    void anEqualPrintIsTheSameRecord();
    void recordsKnowTheirPages();
    void theOldestUnnamedRecordsGo();
    void recordsAreRenamedAndRemoved();
    void oldSettingsFilesAreListedAndLeftAlone();
    void aPrintRecordSaysNothingOfTheComputer();
    void recordsGoAlongWithSaveAs();

private:
    QString document(const QString &name, const QByteArray &text);
    void picture(const QString &name);
    DocumentTab *open(MainWindow *window, const QString &path);
    MainWindow *makeWindow();
    // How wide a picture shows in the tab, of the size that fits.
    static qreal factorAt(DocumentTab *tab, int line, int which = 0);

    std::unique_ptr<QTemporaryDir> m_dir;
    QTemporaryDir m_data;
};

void TestLayouts::initTestCase()
{
    QVERIFY(m_data.isValid());
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
}

void TestLayouts::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    const QString root = m_data.filePath(QString::fromLatin1(QTest::currentTestFunction()));
    QVERIFY(QDir().mkpath(root));
    Settings::instance().useFile(root + QStringLiteral("/settings.ini"));
    SessionManager::setDataDir(root + QStringLiteral("/data"));
}

void TestLayouts::cleanup()
{
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(TextFile::all().isEmpty());
    ReadingLayouts::setTodayForTests({});
    m_dir.reset();
}

QString TestLayouts::document(const QString &name, const QByteArray &text)
{
    const QString path = m_dir->filePath(name);
    return put(path, text) ? path : QString();
}

void TestLayouts::picture(const QString &name)
{
    QImage image(1600, 400, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QVERIFY(image.save(m_dir->filePath(name)));
}

MainWindow *TestLayouts::makeWindow()
{
    auto *window = new MainWindow;
    window->resize(1500, 800);
    window->show();
    return window;
}

DocumentTab *TestLayouts::open(MainWindow *window, const QString &path)
{
    if (!window->openFile(path))
        return nullptr;
    DocumentTab *tab = window->currentTab();
    tab->setViewMode(Mode::Visual);
    if (!tab->visualView() || !QTest::qWaitForWindowExposed(window))
        return nullptr;
    window->grab();
    return tab;
}

qreal TestLayouts::factorAt(DocumentTab *tab, int line, int which)
{
    auto *view = static_cast<ProbeView *>(tab->visualView());
    // (Pictures are decoded after the first paint.)
    for (int i = 0; i < 100; ++i) {
        tab->visualView()->grab();
        const auto figures = tab->visualView()->figuresAtLine(line);
        if (int(figures.size()) > which && figures[size_t(which)].rect.width() > 1) {
            // (Its row is as high as it, not as it was before.)
            qreal top = 0;
            qreal bottom = 0;
            view->boundsOfLine(line, &top, &bottom);
            const QRectF rect = figures[size_t(which)].rect;
            if (!tab->isReadMode() && (bottom - top < rect.bottom() || bottom - top > rect.bottom() + 60))
                return -2;
            return figures[size_t(which)].factor;
        }
        QTest::qWait(20);
    }
    return -1;
}

// ---------------------------------------------------------------------------
// The files

void TestLayouts::safeFileNames_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("safe");
    QTest::newRow("plain") << QStringLiteral("On the train") << QStringLiteral("On the train");
    QTest::newRow("refused by Windows") << QStringLiteral("a<b>c:d\"e/f\\g|h?i*j") << QStringLiteral("a_b_c_d_e_f_g_h_i_j");
    QTest::newRow("a way out") << QStringLiteral("../../x") << QStringLiteral("_._.._x");
    QTest::newRow("dots") << QStringLiteral("..") << QStringLiteral("_");
    QTest::newRow("end") << QStringLiteral("Beamer. . ") << QStringLiteral("Beamer");
    QTest::newRow("hidden") << QStringLiteral(".git") << QStringLiteral("_git");
    QTest::newRow("device") << QStringLiteral("con") << QStringLiteral("_con");
    QTest::newRow("device with a suffix") << QStringLiteral("LPT1.old") << QStringLiteral("_LPT1.old");
    QTest::newRow("not a device") << QStringLiteral("Console") << QStringLiteral("Console");
    QTest::newRow("control") << QStringLiteral("a\tb\nc") << QStringLiteral("a_b_c");
    QTest::newRow("nothing") << QString() << QStringLiteral("_");
    QTest::newRow("long") << QString(300, u'x') << QString(80, u'x');
}

void TestLayouts::safeFileNames()
{
    QFETCH(QString, name);
    QTEST(layouts::safeFileName(name), "safe");
}

void TestLayouts::filesAreWrittenWholeAndRead()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const QString folder = layouts::folderFor(path);
    QCOMPARE(folder, path + QStringLiteral(".layout"));
    QVERIFY(layouts::folderFor({}).isEmpty());
    const QJsonObject json{{QStringLiteral("format"), QStringLiteral("test")}, {QStringLiteral("n"), 1}};

    // Looking makes nothing.
    QVERIFY(layouts::entries(folder, Part::Reading).isEmpty());
    QVERIFY(!layouts::read(folder, Part::Reading, QStringLiteral("a.json"), QStringLiteral("test")));
    QVERIFY(!QFileInfo::exists(folder));

    QCOMPARE(layouts::writeNew(folder, Part::Reading, QStringLiteral("a"), json), QStringLiteral("a.json"));
    QCOMPARE(layouts::read(folder, Part::Reading, QStringLiteral("a.json"), QStringLiteral("test")), std::optional(json));
    QVERIFY(!layouts::read(folder, Part::Reading, QStringLiteral("a.json"), QStringLiteral("other")));
    // Another name when it is taken, in whatever case.
    QCOMPARE(layouts::writeNew(folder, Part::Reading, QStringLiteral("A"), json), QStringLiteral("A (2).json"));
    QCOMPARE(layouts::entries(folder, Part::Reading).size(), 2);
    QVERIFY(layouts::entries(folder, Part::Printing).isEmpty());
    // Only names in the part, never a path.
    QString error;
    for (const QString &name : {QStringLiteral("../out.json"), QStringLiteral("x/y.json"), QStringLiteral("..\\out.json"), QStringLiteral("notes.md")}) {
        QVERIFY2(!layouts::write(folder, Part::Reading, name, json, &error), qPrintable(name));
        QVERIFY(!error.isEmpty());
        QVERIFY(!layouts::remove(folder, Part::Reading, name));
        QVERIFY(!layouts::read(folder, Part::Reading, name, QStringLiteral("test")));
    }
    // A new name; its own in another case too.
    QCOMPARE(layouts::rename(folder, Part::Reading, QStringLiteral("A (2).json"), QStringLiteral("b")), QStringLiteral("b.json"));
    QCOMPARE(layouts::rename(folder, Part::Reading, QStringLiteral("b.json"), QStringLiteral("a")), QStringLiteral("a (2).json"));
    // Nothing is left behind but what was asked for; empty folders go.
    QCOMPARE(everythingIn(folder), (QStringList{QStringLiteral("reading"), QStringLiteral("reading/a (2).json"), QStringLiteral("reading/a.json")}));
    QVERIFY(layouts::remove(folder, Part::Reading, QStringLiteral("a.json")));
    QVERIFY(QFileInfo::exists(folder));
    QVERIFY(layouts::remove(folder, Part::Reading, QStringLiteral("a (2).json")));
    QVERIFY(!QFileInfo::exists(folder));
    QCOMPARE(bytesOf(path), QByteArray("# a\n"));
}

void TestLayouts::brokenLargeAndStrangeFilesAreLeftAlone()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString part = layouts::partPath(folder, Part::Reading);
    QVERIFY(QDir().mkpath(part));
    QVERIFY(put(part + QStringLiteral("/broken.json"), "{\"format\": \"visual-notepad-reading-layout\", \"colu"));
    QVERIFY(put(part + QStringLiteral("/empty.json"), ""));
    QVERIFY(put(part + QStringLiteral("/list.json"), "[1, 2]"));
    QVERIFY(put(part + QStringLiteral("/other.json"), "{\"format\": \"something\", \"columns\": 2}"));
    QVERIFY(put(part + QStringLiteral("/no columns.json"), "{\"format\": \"visual-notepad-reading-layout\"}"));
    QVERIFY(put(part + QStringLiteral("/readme.txt"), "Not ours."));
    QVERIFY(QDir().mkpath(part + QStringLiteral("/folder.json")));
    QByteArray large = "{\"format\": \"visual-notepad-reading-layout\", \"columns\": 1, \"x\": \"";
    large += QByteArray(layouts::mostBytes, 'x') + "\"}";
    QVERIFY(put(part + QStringLiteral("/large.json"), large));
#ifdef Q_OS_UNIX
    // (A pipe would keep whoever opens it waiting.)
    QCOMPARE(::mkfifo(QFile::encodeName(part + QStringLiteral("/pipe.json")).constData(), 0600), 0);
#endif
    const QStringList before = everythingIn(folder);

    ReadingLayouts layouts;
    layouts.setFolder(folder);
    QVERIFY(layouts.layouts().isEmpty());
    layouts.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(layouts.flush());
    QStringList after = everythingIn(folder);
    QVERIFY(after.removeOne(QStringLiteral("reading/1 column.json")));
    QCOMPARE(after, before);
    QCOMPARE(bytesOf(part + QStringLiteral("/large.json")), large);
}

void TestLayouts::theNewestOfAVeryLargeFolderAreRead()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString part = layouts::partPath(folder, Part::Reading);
    QVERIFY(QDir().mkpath(part));
    // The first by name is the oldest.
    for (int columns = 1; columns <= 3; ++columns) {
        const QString path = part + QStringLiteral("/%1.json").arg(columns);
        QVERIFY(put(path, "{\"format\": \"visual-notepad-reading-layout\", \"columns\": " + QByteArray::number(columns) + ", \"x\": \""
                              + QByteArray(layouts::mostBytes * 3 / 4, 'x') + "\"}"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime::currentDateTime().addDays(columns - 10), QFileDevice::FileModificationTime));
    }
    ReadingLayouts layouts;
    layouts.setFolder(folder);
    QCOMPARE(layouts.layouts().size(), 2);
    for (int columns = 1; columns <= 3; ++columns)
        QCOMPARE(layouts.layout(LayoutView{columns, {}}).has_value(), columns > 1);
}

void TestLayouts::linksAreNotFollowed_data()
{
    QTest::addColumn<int>("at"); // The folder, the part, the file.
    QTest::newRow("folder") << 0;
    QTest::newRow("reading") << 1;
    QTest::newRow("file") << 2;
}

// A folder that came from elsewhere may hold links: what they lead to is
// neither read nor written.
void TestLayouts::linksAreNotFollowed()
{
#ifndef Q_OS_UNIX
    QSKIP("QFile::link makes a shortcut here");
#else
    QFETCH(int, at);
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString real = m_dir->filePath(QStringLiteral("elsewhere"));
    {
        ReadingLayouts there;
        there.setFolder(real);
        there.setFigureScale(oneColumn, pictureA, 1, 0.5);
        QVERIFY(there.flush());
    }
    const QString realFile = real + QStringLiteral("/reading/1 column.json");
    const QByteArray bytes = bytesOf(realFile);
    QVERIFY(!bytes.isEmpty());
    if (at == 0) {
        QVERIFY(QFile::link(real, folder));
    } else {
        QVERIFY(QDir().mkpath(at == 1 ? folder : folder + QStringLiteral("/reading")));
        QVERIFY(at == 1 ? QFile::link(real + QStringLiteral("/reading"), folder + QStringLiteral("/reading"))
                        : QFile::link(realFile, folder + QStringLiteral("/reading/1 column.json")));
    }
    const QStringList before = everythingIn(real);

    ReadingLayouts layouts;
    layouts.setFolder(folder);
    QVERIFY(layouts.layouts().isEmpty());
    QSignalSpy failed(&layouts, &ReadingLayouts::couldNotSave);
    layouts.setFigureScale(oneColumn, pictureA, 1, 0.7);
    // Beside a link for a file there is room for another; not in one.
    QCOMPARE(layouts.flush(), at == 2);
    QCOMPARE(failed.size(), at == 2 ? 0 : 1);
    QCOMPARE(sizeIn(layouts, oneColumn, pictureA), 0.7);
    QCOMPARE(bytesOf(realFile), bytes);
    QCOMPARE(everythingIn(real), before);
    QCOMPARE(QFileInfo::exists(folder + QStringLiteral("/reading/1 column (2).json")), at == 2);

    // Nor are the records of prints.
    const print::PrintRecords records({}, folder);
    if (at == 0) {
        QString error;
        QVERIFY(records.add(print::PrintSettings(), &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QCOMPARE(everythingIn(real), before);
    }
#endif
}

// ---------------------------------------------------------------------------
// Which picture is which

void TestLayouts::picturesAreKnownByTheirAddress_data()
{
    QTest::addColumn<QByteArray>("markdown");
    QTest::addColumn<QStringList>("ids");
    const auto row = [](const char *name, const char *markdown, const QStringList &addresses) {
        QStringList ids;
        for (const QString &address : addresses)
            ids << figures::pictureId(address);
        QTest::newRow(name) << QByteArray(markdown) << ids;
    };
    row("plain", "![a](a.png)", {QStringLiteral("a.png")});
    row("two of one", "![a](a.png) and ![b](a.png)", {QStringLiteral("a.png"), QStringLiteral("a.png")});
    row("a space", "![a](<my pictures/a.png>)", {QStringLiteral("my pictures/a.png")});
    row("an ampersand", "![a](a.png?x=1&y=2)", {QStringLiteral("a.png?x=1&y=2")});
    row("by reference", "![a][p]\n\n[p]: a.png \"Title\"", {QStringLiteral("a.png")});
    row("html", "<IMG alt='x > y' src = 'a.png'>", {QStringLiteral("a.png")});
    row("in a comment", "<!-- <img src=\"a.png\"> -->\n\nText", {});
    row("in a list", "- one ![a](a.png)\n- two\n  ![b](b.png)", {QStringLiteral("a.png"), QStringLiteral("b.png")});
    row("in the text", "![a](data:image/png;base64,AAAA)", {});
}

// The ids read from the HTML are those of the pictures as they are drawn.
void TestLayouts::picturesAreKnownByTheirAddress()
{
    QFETCH(QByteArray, markdown);
    QFETCH(QStringList, ids);
    QTextDocument doc(QString::fromUtf8(markdown));
    MarkdownModel model(&doc);
    model.flush();
    QStringList found;
    for (const core::Block &block : model.parsedBlocks()) {
        for (const figures::Found &figure : figures::find(block))
            found << figure.id;
    }
    QCOMPARE(found, ids);

    // As they are drawn. (Those not there are no figures: these are.)
    if (ids.isEmpty() || markdown.contains('?'))
        return;
    QVERIFY(QDir().mkpath(m_dir->filePath(QStringLiteral("my pictures"))));
    picture(QStringLiteral("a.png"));
    picture(QStringLiteral("b.png"));
    picture(QStringLiteral("my pictures/a.png"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, document(QStringLiteral("p.md"), markdown + "\n"));
    QVERIFY(tab);
    const auto drawn = [&] {
        tab->visualView()->grab();
        QStringList all;
        for (int line = 0; line < tab->document()->blockCount(); ++line) {
            if (line > 0 && rowAt(tab, line) == rowAt(tab, line - 1))
                continue;
            for (const auto &figure : tab->visualView()->figuresAtLine(line))
                all << figure.id;
        }
        return all;
    };
    QTRY_COMPARE(drawn(), ids);
}

// Which of the same picture one is, however the HTML of a block is cut.
void TestLayouts::picturesAreCountedInTheDocument()
{
    QTextDocument doc(QStringLiteral("![](a.png) ![](b.png) ![](a.png)\n\n![](a.png)\n\n```mermaid\ngraph LR\n A-->B\n```\n"));
    MarkdownModel model(&doc);
    model.flush();
    const auto blocks = model.parsedBlocks();
    const FigureIndex index(blocks);
    QCOMPARE(index.count(pictureA), 3);
    QCOMPARE(index.count(pictureB), 1);
    QCOMPARE(index.before(pictureA, {0, 0}), 0);
    QCOMPARE(index.before(pictureA, {1, 0}), 2);
    QCOMPARE(index.before(pictureA, {5, 0}), 3);
    QCOMPARE(index.count(figures::pictureId(QStringLiteral("none"))), 0);
    const FigureScales all{{pictureA, {{2, 0.5}, {3, 0.7}}}, {pictureB, {{4, 2}}}};
    QCOMPARE(index.scalesAt(all, figures::find(blocks[0]), {0, 0}), (FigureScales{{pictureA, {{2, 0.5}}}}));
    QCOMPARE(index.scalesAt(all, figures::find(blocks[1]), {1, 0}), (FigureScales{{pictureA, {{1, 0.7}}}}));
}

// ---------------------------------------------------------------------------
// The layouts of a document

void TestLayouts::nothingIsMadeBeforeAChange()
{
    picture(QStringLiteral("a.png"));
    const QStringList before{QStringLiteral("a.png"), QStringLiteral("notes.md")};
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    tab->setColumns(true);
    tab->setReadColumns(2);
    tab->setReadChars(50);
    window->grab();
    tab->setColumns(false);
    tab->file()->readingLayouts()->forget(scrollView);
    tab->file()->readingLayouts()->setFigureScale(scrollView, pictureA, 1, 1); // (As it is.)
    QVERIFY(tab->file()->readingLayouts()->flush());
    QVERIFY(tab->save(path));
    QCOMPARE(everythingIn(m_dir->path()), before);
}

void TestLayouts::aViewShowsTheNearestLayout()
{
    ReadingLayouts layouts;
    QVERIFY(!layouts.shownIn(twoColumns));
    layouts.setFigureScale(scrollView, pictureA, 1, 0.1);
    QCOMPARE(layouts.shownIn(twoColumns), scrollView); // The last choice.
    // (Each its own size: what the nearest one had is made another.)
    layouts.setFigureScale({2, {}}, pictureA, 1, 0.2);
    layouts.setFigureScale({4, {}}, pictureA, 1, 0.4);
    layouts.setFigureScale({6, {}}, pictureA, 1, 0.6);
    QVERIFY(layouts.saveAs(QStringLiteral("Mine"), scrollView, 5, 70));
    // Fewer columns first, the nearest; then more.
    QCOMPARE(layouts.shownIn({9, {}}), (LayoutView{6, {}}));
    QCOMPARE(layouts.shownIn({5, {}}), (LayoutView{4, {}}));
    QCOMPARE(layouts.shownIn({3, {}}), (LayoutView{2, {}}));
    QCOMPARE(layouts.shownIn({1, {}}), (LayoutView{2, {}}));
    QCOMPARE(layouts.shownIn({2, {}}), (LayoutView{2, {}}));
    QCOMPARE(sizeIn(layouts, {5, {}}, pictureA), 0.4);
    // Scroll without one: the fewest columns.
    layouts.forget(scrollView); // (Stays, at the defaults: there are others.)
    QCOMPARE(sizeIn(layouts, scrollView, pictureA), 1.0);
    ReadingLayouts others;
    others.setFigureScale({3, {}}, pictureA, 1, 0.3);
    others.setFigureScale({2, {}}, pictureA, 1, 0.2);
    QCOMPARE(others.shownIn(scrollView), (LayoutView{2, {}}));
}

void TestLayouts::changingAViewMakesItsOwn()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    {
        ReadingLayouts layouts;
        layouts.setFolder(folder);
        layouts.setFigureScale(oneColumn, pictureA, 1, 0.5);
        layouts.setFigureScale(twoColumns, pictureB, 2, 1.4);
        QCOMPARE(sizeIn(layouts, twoColumns, pictureA), 0.5); // Started from one column's.
        QCOMPARE(sizeIn(layouts, oneColumn, pictureB, 2), 1.0);
        layouts.setFigureScale(twoColumns, pictureA, 1, 1);
        QCOMPARE(sizeIn(layouts, oneColumn, pictureA), 0.5);
        QCOMPARE(layouts.layouts().size(), 2);
    } // (Going, it writes.)
    ReadingLayouts again;
    again.setFolder(folder);
    QCOMPARE(sizeIn(again, oneColumn, pictureA), 0.5);
    QCOMPARE(sizeIn(again, twoColumns, pictureA), 1.0);
    QCOMPARE(sizeIn(again, twoColumns, pictureB, 2), 1.4);
    QCOMPARE(everythingIn(folder), (QStringList{QStringLiteral("reading"), QStringLiteral("reading/1 column.json"), QStringLiteral("reading/2 columns.json")}));
    const QJsonObject json = jsonOf(folder + QStringLiteral("/reading/2 columns.json"));
    QCOMPARE(json.value(QStringLiteral("format")).toString(), QStringLiteral("visual-notepad-reading-layout"));
    QCOMPARE(json.value(QStringLiteral("version")).toInt(), 1);
    QCOMPARE(json.value(QStringLiteral("columns")).toInt(), 2);
    const QJsonArray pictures{QJsonObject{{QStringLiteral("address"), QStringLiteral("b.png")},
                                          {QStringLiteral("size"), 1.4},
                                          {QStringLiteral("which"), 2}}};
    QCOMPARE(json.value(QStringLiteral("pictures")).toArray(), pictures);
}

// The folder is sent to other people: no address in it tells of this
// computer, its user or a password.
void TestLayouts::theFileSaysNothingOfTheComputer()
{
    const QStringList secret{QStringLiteral("/home/jo/secret.png"), QStringLiteral("file:///home/jo/secret.png"),
                             QStringLiteral("C:\\Users\\jo\\secret.png"), QStringLiteral("C:/Users/jo/secret.png"),
                             QStringLiteral("\\\\server\\jo\\secret.png"), QStringLiteral("//server/jo/secret.png"),
                             QStringLiteral("~/jo/secret.png"), QStringLiteral("%2Fhome%2Fjo%2Fsecret.png"),
                             QStringLiteral("https://jo:secret@example.com/a.png")};
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    ReadingLayouts layouts;
    layouts.setFolder(folder);
    for (const QString &address : secret)
        layouts.setFigureScale(oneColumn, figures::pictureId(address), 1, 0.5);
    layouts.setFigureScale(oneColumn, figures::pictureId(QStringLiteral("https://example.com/a.png")), 1, 0.5);
    QVERIFY(layouts.flush());
    const QByteArray bytes = bytesOf(folder + QStringLiteral("/reading/1 column.json"));
    QVERIFY(bytes.contains("https://example.com/a.png"));
    QVERIFY2(!bytes.contains("secret") && !bytes.contains("jo"), bytes.constData());
    QVERIFY(!bytes.contains(m_dir->path().toUtf8()));
    // They are found again all the same.
    ReadingLayouts again;
    again.setFolder(folder);
    for (const QString &address : secret)
        QCOMPARE(sizeIn(again, oneColumn, figures::pictureId(address)), 0.5);
}

// A newer version's file, or one a person wrote in: what is not known here
// is still there when it is written again.
void TestLayouts::whatIsNotUnderstoodIsKept()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString file = folder + QStringLiteral("/reading/mine own name.json");
    QVERIFY(QDir().mkpath(folder + QStringLiteral("/reading")));
    QVERIFY(put(file, R"({"format": "visual-notepad-reading-layout", "version": 7, "columns": 2,
        "groups": [{"pictures": [1, 2], "beside": true}], "note": "for the talk",
        "pictures": [{"address": "a.png", "size": 0.5}, {"video": "b.mp4", "size": 2}, "odd"]})"));
    ReadingLayouts layouts;
    layouts.setFolder(folder);
    QCOMPARE(sizeIn(layouts, twoColumns, pictureA), 0.5);
    layouts.setFigureScale(twoColumns, pictureA, 1, 0.8);
    QVERIFY(layouts.flush());
    const QJsonObject json = jsonOf(file);
    QCOMPARE(json.value(QStringLiteral("version")).toInt(), 7);
    QCOMPARE(json.value(QStringLiteral("note")).toString(), QStringLiteral("for the talk"));
    QCOMPARE(json.value(QStringLiteral("groups")).toArray().size(), 1);
    const QJsonArray pictures = json.value(QStringLiteral("pictures")).toArray();
    QCOMPARE(pictures.size(), 3);
    QCOMPARE(pictures.at(0).toObject().value(QStringLiteral("size")).toDouble(), 0.8);
    QCOMPARE(pictures.at(1).toObject().value(QStringLiteral("video")).toString(), QStringLiteral("b.mp4"));
    QCOMPARE(pictures.at(2).toString(), QStringLiteral("odd"));
    QCOMPARE(everythingIn(folder).size(), 2);
}

void TestLayouts::sizesOfPicturesGoneAreKeptForAWhile()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    QTextDocument doc(QStringLiteral("![](a.png)\n\n![](a.png)\n\n![](b.png)\n"));
    MarkdownModel model(&doc);
    model.flush();
    ReadingLayouts layouts;
    layouts.setFolder(folder);
    layouts.setFigureCounts([&]() -> std::optional<FigureIndex> { return FigureIndex(model.parsedBlocks()); });
    ReadingLayouts::setTodayForTests(QDate(2026, 12, 1));
    layouts.setFigureScale(oneColumn, pictureA, 1, 0.5);
    layouts.setFigureScale(oneColumn, pictureA, 2, 0.6);
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.7);
    QVERIFY(layouts.flush());
    QVERIFY(!bytesOf(folder + QStringLiteral("/reading/1 column.json")).contains("goneSince"));

    // The second of a.png is taken out, for longer than an undo.
    doc.setPlainText(QStringLiteral("![](a.png)\n\n![](b.png)\n"));
    model.flush();
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.8);
    QVERIFY(layouts.flush());
    QVERIFY(bytesOf(folder + QStringLiteral("/reading/1 column.json")).contains("\"goneSince\": \"2026-12-01\""));
    ReadingLayouts::setTodayForTests(QDate(2026, 12, 20));
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.9);
    QVERIFY(layouts.flush());
    QCOMPARE(sizeIn(layouts, oneColumn, pictureA, 2), 0.6);
    // It comes back, with its size, and is gone again from another day on.
    doc.setPlainText(QStringLiteral("![](a.png)\n\n![](b.png)\n\n![](a.png)\n"));
    model.flush();
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.8);
    QVERIFY(layouts.flush());
    QVERIFY(!bytesOf(folder + QStringLiteral("/reading/1 column.json")).contains("goneSince"));
    doc.setPlainText(QStringLiteral("![](a.png)\n\n![](b.png)\n"));
    model.flush();
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.9);
    QVERIFY(layouts.flush());
    ReadingLayouts::setTodayForTests(QDate(2027, 1, 19));
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.8);
    QVERIFY(layouts.flush());
    QCOMPARE(sizeIn(layouts, oneColumn, pictureA, 2), 0.6); // 30 days.
    ReadingLayouts::setTodayForTests(QDate(2027, 1, 20));
    layouts.setFigureScale(oneColumn, pictureB, 1, 0.9);
    QVERIFY(layouts.flush());
    QCOMPARE(sizeIn(layouts, oneColumn, pictureA, 2), 1.0);
    QCOMPARE(sizeIn(layouts, oneColumn, pictureA, 1), 0.5);

    // However many come and go, no more than so many are kept.
    for (int i = 0; i < ReadingLayouts::mostGone + 50; ++i)
        layouts.setFigureScale(oneColumn, figures::pictureId(QStringLiteral("%1.png").arg(i)), 1, 0.5);
    QVERIFY(layouts.flush());
    QCOMPARE(jsonOf(folder + QStringLiteral("/reading/1 column.json")).value(QStringLiteral("pictures")).toArray().size(),
             ReadingLayouts::mostGone + 2);
}

void TestLayouts::onlyTheChangedViewIsWritten()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    mine.setFigureScale(twoColumns, pictureA, 1, 0.6);
    QVERIFY(mine.flush());
    const QDateTime twoWritten = QFileInfo(folder + QStringLiteral("/reading/2 columns.json")).lastModified();
    // Another computer (a synchronized folder) changes two columns, adds
    // three and takes one column's away.
    {
        ReadingLayouts other;
        other.setFolder(folder);
        other.setFigureScale(twoColumns, pictureA, 1, 0.9);
        other.setFigureScale({3, {}}, pictureA, 1, 1.2);
        QVERIFY(other.flush());
    }
    const QByteArray two = bytesOf(folder + QStringLiteral("/reading/2 columns.json"));
    mine.setFigureScale(oneColumn, pictureA, 1, 0.7);
    QVERIFY(mine.flush());
    QCOMPARE(bytesOf(folder + QStringLiteral("/reading/2 columns.json")), two);
    QCOMPARE(sizeIn(mine, twoColumns, pictureA), 0.6); // (Not looked at again yet.)
    // (Told apart though both were written in one tick of the disk's clock.)
    {
        QFile file(folder + QStringLiteral("/reading/2 columns.json"));
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(twoWritten, QFileDevice::FileModificationTime));
    }
    QSignalSpy changed(&mine, &ReadingLayouts::changed);
    mine.refresh();
    QCOMPARE(changed.size(), 1);
    QCOMPARE(sizeIn(mine, twoColumns, pictureA), 0.9);
    QCOMPARE(sizeIn(mine, {3, {}}, pictureA), 1.2);
    QCOMPARE(sizeIn(mine, oneColumn, pictureA), 0.7);
    mine.refresh();
    QCOMPARE(changed.size(), 1);
    QVERIFY(QFile::remove(folder + QStringLiteral("/reading/1 column.json")));
    mine.refresh();
    QVERIFY(!mine.layout(oneColumn));
}

// The file of the very view changed here was replaced too: what was changed
// here is written, with what the other put in that is not known here; and it
// is a whole file, not the old one written into.
void TestLayouts::aFileReplacedByAnotherProgram()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString file = folder + QStringLiteral("/reading/1 column.json");
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(mine.flush());
    QJsonObject json = jsonOf(file);
    json.insert(QStringLiteral("note"), QStringLiteral("added"));
    json.insert(QStringLiteral("pictures"), QJsonArray());
    QVERIFY(put(file + QStringLiteral(".new"), QJsonDocument(json).toJson()));
    QVERIFY(QFile::remove(file));
    QVERIFY(QFile::rename(file + QStringLiteral(".new"), file));
    mine.setFigureScale(oneColumn, pictureB, 1, 0.6);
    mine.refresh(); // (Coming back to the window must not take it away.)
    QVERIFY(mine.flush());
    json = jsonOf(file);
    QCOMPARE(json.value(QStringLiteral("note")).toString(), QStringLiteral("added"));
    QCOMPARE(json.value(QStringLiteral("pictures")).toArray().size(), 2);
    // Taken away meanwhile: it is made again.
    QVERIFY(QDir(folder).removeRecursively());
    mine.setFigureScale(oneColumn, pictureB, 1, 0.7);
    QVERIFY(mine.flush());
    QCOMPARE(jsonOf(file).value(QStringLiteral("pictures")).toArray().size(), 2);
}

void TestLayouts::aBrokenLayoutIsNotOverwritten()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString file = folder + QStringLiteral("/reading/1 column.json");
    QVERIFY(QDir().mkpath(folder + QStringLiteral("/reading")));
    QVERIFY(put(file, "{ broken"));
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(mine.flush());
    QCOMPARE(bytesOf(file), QByteArray("{ broken"));
    QVERIFY(QFileInfo::exists(folder + QStringLiteral("/reading/1 column (2).json")));
    // It breaks after it was read, too (another program is still writing it).
    const QString second = folder + QStringLiteral("/reading/1 column (2).json");
    QVERIFY(put(second, "half"));
    mine.setFigureScale(oneColumn, pictureA, 1, 0.6);
    QVERIFY(mine.flush());
    QCOMPARE(bytesOf(second), QByteArray("half"));
    ReadingLayouts again;
    again.setFolder(folder);
    QCOMPARE(sizeIn(again, oneColumn, pictureA), 0.6);
}

void TestLayouts::changesAreSavedSoon()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(!mine.isSaved());
    QVERIFY(!QFileInfo::exists(folder)); // (Not in the click.)
    QTRY_VERIFY_WITH_TIMEOUT(mine.isSaved(), 8000);
    QCOMPARE(everythingIn(folder).size(), 2);
    // For a document without a file they wait for one.
    ReadingLayouts untitled;
    untitled.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(!untitled.isSaved());
    QVERIFY(!untitled.flush());
    QCOMPARE(sizeIn(untitled, oneColumn, pictureA), 0.5);
}

void TestLayouts::namedLayouts()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString train = QStringLiteral("On the train: <2 h?>");
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(twoColumns, pictureA, 1, 0.5);
    QVERIFY(mine.saveAs(train, twoColumns, 2, 55));
    QVERIFY(!mine.saveAs(train.toUpper(), twoColumns, 2, 55)); // There is one.
    QVERIFY(!mine.saveAs(QStringLiteral("  \n"), twoColumns, 2, 55));
    QVERIFY(mine.saveAs(QStringLiteral("scroll"), scrollView, 0, 75)); // (Not the view.)
    mine.setFigureScale({0, train}, pictureA, 1, 0.8);
    mine.setChars(train, 60);
    QCOMPARE(sizeIn(mine, twoColumns, pictureA), 0.5); // Its own sizes.
    QVERIFY(mine.flush());
    QCOMPARE(everythingIn(folder),
             (QStringList{QStringLiteral("reading"), QStringLiteral("reading/2 columns.json"),
                          QStringLiteral("reading/On the train_ _2 h__.json"), QStringLiteral("reading/scroll.json")}));
    {
        ReadingLayouts again;
        again.setFolder(folder);
        const auto info = again.layout({0, train});
        QVERIFY(info);
        QCOMPARE(info->view.name, train); // As it was typed.
        QCOMPARE(info->view.columns, 2);
        QCOMPARE(info->chars, 60);
        QCOMPARE(sizeIn(again, {0, train}, pictureA), 0.8);
        QVERIFY(!again.layout(scrollView));
        QCOMPARE(again.shownIn(scrollView), twoColumns); // Never a named one.
    }
    // Another name, its file with it.
    QSignalSpy renamed(&mine, &ReadingLayouts::renamed);
    QVERIFY(!mine.rename(train, QStringLiteral("SCROLL")));
    QVERIFY(mine.rename(train, QStringLiteral("CON")));
    QCOMPARE(renamed.size(), 1);
    QVERIFY(mine.flush());
    QVERIFY(QFileInfo::exists(folder + QStringLiteral("/reading/_CON.json")));
    QCOMPARE(everythingIn(folder).size(), 4);
    QVERIFY(mine.rename(QStringLiteral("CON"), QStringLiteral("con"))); // Its own, in another case.
    QVERIFY(mine.flush());
    QCOMPARE(everythingIn(folder).size(), 4);
    QCOMPARE(mine.layouts().size(), 3);
    // (Named again before it was ever written: one file.)
    QVERIFY(mine.saveAs(QStringLiteral("first"), twoColumns, 2, 55));
    QVERIFY(mine.rename(QStringLiteral("first"), QStringLiteral("then")));
    QVERIFY(mine.flush());
    QVERIFY(QFileInfo::exists(folder + QStringLiteral("/reading/then.json")));
    QCOMPARE(everythingIn(folder).size(), 5);
}

void TestLayouts::forgettingAView()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    mine.setFigureScale(twoColumns, pictureA, 1, 0.6);
    QVERIFY(mine.flush());
    // The other's sizes must not take its place.
    mine.forget(twoColumns);
    QCOMPARE(sizeIn(mine, twoColumns, pictureA), 1.0);
    QVERIFY(mine.flush());
    {
        ReadingLayouts again;
        again.setFolder(folder);
        QCOMPARE(sizeIn(again, twoColumns, pictureA), 1.0);
        QCOMPARE(sizeIn(again, oneColumn, pictureA), 0.5);
    }
    // A named one stays what it is.
    QVERIFY(mine.saveAs(QStringLiteral("x"), oneColumn, 1, 60));
    mine.forget({0, QStringLiteral("x")});
    QCOMPARE(mine.layout({0, QStringLiteral("x")})->chars, 60);
    QCOMPARE(sizeIn(mine, {0, QStringLiteral("x")}, pictureA), 1.0);

    // The only one there is goes, and with it the folder.
    const QString other = layouts::folderFor(document(QStringLiteral("other.md"), "# a\n"));
    mine.setFolder(other);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(mine.flush());
    QVERIFY(QFileInfo::exists(other));
    mine.forget(oneColumn);
    QVERIFY(mine.flush());
    QVERIFY(!QFileInfo::exists(other));
}

void TestLayouts::aFolderThatCannotBeWritten()
{
#ifndef Q_OS_UNIX
    QSKIP("Needs a folder without write permission");
#else
    if (::geteuid() == 0)
        QSKIP("Root writes anywhere");
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QFile::Permissions was = QFile::permissions(m_dir->path());
    QVERIFY(QFile::setPermissions(m_dir->path(), QFile::ReadOwner | QFile::ExeOwner));
    const auto restore = qScopeGuard([&] { QFile::setPermissions(m_dir->path(), was); });
    ReadingLayouts mine;
    mine.setFolder(folder);
    QSignalSpy failed(&mine, &ReadingLayouts::couldNotSave);
    mine.setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(!mine.flush());
    mine.setFigureScale(oneColumn, pictureA, 1, 0.6);
    QVERIFY(!mine.flush());
    QCOMPARE(failed.size(), 1); // Said once.
    QCOMPARE(sizeIn(mine, oneColumn, pictureA), 0.6);
    mine.refresh();
    QCOMPARE(sizeIn(mine, oneColumn, pictureA), 0.6);
    QVERIFY(!QFileInfo::exists(folder));
    // Saved after all, once it can be.
    QVERIFY(QFile::setPermissions(m_dir->path(), was));
    QVERIFY(mine.flush());
    QCOMPARE(jsonOf(folder + QStringLiteral("/reading/1 column.json")).value(QStringLiteral("pictures")).toArray().size(), 1);
#endif
}

// The layout goes with its one file, whatever became of that file meanwhile.
void TestLayouts::deletingANamedLayout()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString part = layouts::partPath(folder, Part::Reading);
    const QString name = QStringLiteral("Train");
    ReadingLayouts mine;
    mine.setFolder(folder);
    QSignalSpy removed(&mine, &ReadingLayouts::removed);
    QVERIFY(!mine.removeNamed({}));
    mine.setFigureScale(twoColumns, pictureA, 1, 0.5);
    QVERIFY(mine.saveAs(name, twoColumns, 2, 55));
    QVERIFY(mine.saveAs(QStringLiteral("Bus"), twoColumns, 2, 55));
    QVERIFY(mine.flush());
    QVERIFY(mine.removeNamed(QStringLiteral("TRAIN")));
    QCOMPARE(removed.size(), 1);
    QVERIFY(!mine.hasName(name));
    QVERIFY(mine.isSaved()); // (At once, not in a moment.)
    QCOMPARE(everythingIn(folder), (QStringList{QStringLiteral("reading"), QStringLiteral("reading/2 columns.json"), QStringLiteral("reading/Bus.json")}));

    // Before it was ever written, and while it is being written.
    QVERIFY(mine.saveAs(name, twoColumns, 2, 55));
    QVERIFY(mine.removeNamed(name));
    QVERIFY(mine.flush());
    QVERIFY(!QFileInfo::exists(part + QStringLiteral("/Train.json")));
    // Named anew and not written yet: its file has the old name.
    QVERIFY(mine.saveAs(name, twoColumns, 2, 55));
    QVERIFY(mine.flush());
    QVERIFY(mine.rename(name, QStringLiteral("Tram")));
    QVERIFY(mine.removeNamed(QStringLiteral("Tram")));
    mine.refresh();
    QCOMPARE(mine.layouts().size(), 2);
    QCOMPARE(everythingIn(part).size(), 2);

    // The file is gone already; or it is another layout's by now.
    QVERIFY(QFile::remove(part + QStringLiteral("/Bus.json")));
    QVERIFY(mine.removeNamed(QStringLiteral("Bus")));
    QVERIFY(!mine.hasName(QStringLiteral("Bus")));
    QVERIFY(mine.saveAs(name, twoColumns, 2, 55));
    QVERIFY(mine.flush());
    QJsonObject json = jsonOf(part + QStringLiteral("/Train.json"));
    json.insert(QStringLiteral("name"), QStringLiteral("Theirs"));
    QVERIFY(put(part + QStringLiteral("/Train.json"), QJsonDocument(json).toJson()));
    QVERIFY(mine.removeNamed(name));
    QVERIFY(!mine.hasName(name));
    QVERIFY(mine.hasName(QStringLiteral("Theirs")));
    // An older copy (a synchronized folder makes them) is not hidden.
    json.insert(QStringLiteral("changed"), QStringLiteral("2020-01-01T00:00:00Z"));
    QVERIFY(put(part + QStringLiteral("/Theirs (copy).json"), QJsonDocument(json).toJson()));
    mine.refresh();
    QVERIFY(mine.removeNamed(QStringLiteral("Theirs")));
    QVERIFY(mine.hasName(QStringLiteral("Theirs")));
    QVERIFY(mine.removeNamed(QStringLiteral("Theirs")));
    QVERIFY(!mine.hasName(QStringLiteral("Theirs")));
    QCOMPARE(everythingIn(part), QStringList{QStringLiteral("2 columns.json")});

    // The last file: the folders go too.
    const QString other = layouts::folderFor(document(QStringLiteral("other.md"), "# a\n"));
    mine.setFolder(other);
    QVERIFY(mine.saveAs(name, scrollView, 0, 55));
    QVERIFY(mine.flush());
    QVERIFY(QFileInfo::exists(other));
    QVERIFY(mine.removeNamed(name));
    QVERIFY(!QFileInfo::exists(other));
}

// It must not seem deleted, and be there again another day.
void TestLayouts::aLayoutThatCannotBeDeletedStays()
{
    const QString folder = layouts::folderFor(document(QStringLiteral("notes.md"), "# a\n"));
    const QString part = layouts::partPath(folder, Part::Reading);
    const QString file = part + QStringLiteral("/Train.json");
    const QString name = QStringLiteral("Train");
    ReadingLayouts mine;
    mine.setFolder(folder);
    mine.setFigureScale(twoColumns, pictureA, 1, 0.5);
    QVERIFY(mine.saveAs(name, twoColumns, 2, 55));
    QVERIFY(mine.flush());
    const QByteArray bytes = bytesOf(file);
    QSignalSpy removed(&mine, &ReadingLayouts::removed);
    const auto stays = [&] {
        QString error;
        return !mine.removeNamed(name, &error) && !error.isEmpty() && mine.hasName(name)
               && sizeIn(mine, {0, name}, pictureA) == 0.5 && removed.isEmpty();
    };
    // Broken (another program is writing it).
    QVERIFY(put(file, "{ half"));
    QVERIFY(stays());
    QCOMPARE(bytesOf(file), QByteArray("{ half"));
#ifdef Q_OS_UNIX
    // A link in its place: neither it nor what it leads to goes.
    const QString elsewhere = m_dir->filePath(QStringLiteral("elsewhere.json"));
    QVERIFY(put(elsewhere, bytes));
    QVERIFY(QFile::remove(file));
    QVERIFY(QFile::link(elsewhere, file));
    QVERIFY(stays());
    QVERIFY(QFileInfo(file).isSymLink());
    QCOMPARE(bytesOf(elsewhere), bytes);
    QVERIFY(QFile::remove(file));
    // In place of the folder, too.
    QVERIFY(put(file, bytes));
    const QString moved = m_dir->filePath(QStringLiteral("moved"));
    QVERIFY(QDir().rename(folder, moved));
    QVERIFY(QFile::link(moved, folder));
    QVERIFY(stays());
    QCOMPARE(bytesOf(moved + QStringLiteral("/reading/Train.json")), bytes);
    QVERIFY(QFile::remove(folder));
    QVERIFY(QDir().rename(moved, folder));
    if (::geteuid() == 0)
        QSKIP("Root writes anywhere");
    // A folder that cannot be written, or not even be looked into.
    const QFile::Permissions was = QFile::permissions(part);
    const auto restore = qScopeGuard([&] { QFile::setPermissions(part, was); });
    QVERIFY(QFile::setPermissions(part, QFile::ReadOwner | QFile::ExeOwner));
    QVERIFY(stays());
    QVERIFY(QFile::setPermissions(part, QFile::Permissions()));
    QVERIFY(stays());
    QVERIFY(QFile::setPermissions(part, was));
    QCOMPARE(bytesOf(file), bytes);
#else
    QVERIFY(put(file, bytes));
#endif
    // Then it can.
    QString error;
    QVERIFY2(mine.removeNamed(name, &error), qPrintable(error));
    QVERIFY(!QFileInfo::exists(file));
}

// ---------------------------------------------------------------------------
// In tabs

// The whole of it: sizes set in Scroll, in one and in two columns are there
// again, each in its view, when the document is opened another time.
void TestLayouts::sizesComeBackInEachView()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "# Title\n\n![a](a.png)\n\ntext\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    QCOMPARE(tab->layoutView(), scrollView);
    QCOMPARE(factorAt(tab, 2), 1.0);
    layouts->setFigureScale(tab->layoutView(), pictureA, 1, 0.3);
    QCOMPARE(factorAt(tab, 2), 0.3);
    tab->setColumns(true);
    tab->setReadColumns(1);
    QCOMPARE(tab->layoutView(), oneColumn);
    QCOMPARE(factorAt(tab, 2), 0.3); // (The nearest there is.)
    layouts->setFigureScale(tab->layoutView(), pictureA, 1, 0.5);
    QCOMPARE(factorAt(tab, 2), 0.5);
    tab->setReadColumns(2);
    QCOMPARE(tab->layoutView(), twoColumns);
    QCOMPARE(factorAt(tab, 2), 0.5);
    layouts->setFigureScale(tab->layoutView(), pictureA, 1, 0.7);
    QCOMPARE(factorAt(tab, 2), 0.7);
    // Closed at once: nothing waits for the timer.
    delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(TextFile::all().isEmpty());
    QVERIFY(bytesOf(path).startsWith("# Title")); // (The document has no word of it.)

    window = makeWindow();
    tab = open(window, path);
    QVERIFY(tab);
    QCOMPARE(factorAt(tab, 2), 0.3);
    tab->setColumns(true);
    tab->setReadColumns(1);
    QCOMPARE(factorAt(tab, 2), 0.5);
    tab->setReadColumns(2);
    QCOMPARE(factorAt(tab, 2), 0.7);
    // Too narrow for two: it is one column that shows, with its sizes.
    window->resize(500, 700);
    QTRY_COMPARE(tab->layoutView(), oneColumn);
    QCOMPARE(factorAt(tab, 2), 0.5);
    window->resize(1500, 800);
    QTRY_COMPARE(tab->layoutView(), twoColumns);
    QCOMPARE(factorAt(tab, 2), 0.7);
}

// The + and - of the bar over a picture, on the second of one picture.
void TestLayouts::theBarSizesThePictureInItsView()
{
    // Each picture on its own (as a group: test_picture_groups).
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("below"));
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n\n![again](a.png)\n\n- item\n\n  ![third](a.png)\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    tab->setVisualLocked(true);
    VisualView *view = tab->visualView();
    QCOMPARE(factorAt(tab, 2), 1.0);
    const QPoint at(int(view->viewport()->width() / 2), 0);
    // (Down the view until the bar is over the second picture.)
    QToolButton *smaller = nullptr;
    const auto pointAtPicture = [&](int number) {
        int seen = 0;
        bool over = false;
        for (int y = 5; y < view->viewport()->height(); y += 5) {
            QTest::mouseMove(view->viewport(), QPoint(at.x() / 2, y));
            const auto *bar = view->viewport()->findChild<QWidget *>(QStringLiteral("FigureBar"));
            const bool now = bar && bar->isVisible();
            seen += now && !over;
            over = now;
            if (now && seen == number) {
                for (QToolButton *button : bar->findChildren<QToolButton *>()) {
                    if (button->text() == QStringLiteral("−"))
                        smaller = button;
                }
                return true;
            }
        }
        return false;
    };
    QVERIFY(pointAtPicture(2));
    QTest::mouseClick(smaller, Qt::LeftButton);
    QTest::mouseClick(smaller, Qt::LeftButton);
    QVERIFY(smaller->parentWidget()->isVisible()); // It stays over it.
    QCOMPARE(factorAt(tab, 2), 0.8);
    QCOMPARE(factorAt(tab, 0), 1.0);
    QCOMPARE(sizeIn(*tab->file()->readingLayouts(), scrollView, pictureA, 2), 0.8);
    // One in a list is the third.
    tab->file()->readingLayouts()->setFigureScale(scrollView, pictureA, 3, 0.4);
    QTRY_COMPARE(factorAt(tab, 6), 0.4);
    QCOMPARE(factorAt(tab, 2), 0.8);
    QVERIFY(tab->file()->readingLayouts()->flush());
    QCOMPARE(jsonOf(path + QStringLiteral(".layout/reading/scroll.json")).value(QStringLiteral("pictures")).toArray().size(), 2);
}

// The text around pictures is edited, and pictures are moved: each keeps its size.
void TestLayouts::sizesFollowPicturesInTheText()
{
    // Each picture on its own (as a group: test_picture_groups).
    Settings::instance().setValue(key::picturesTogether, QStringLiteral("below"));
    for (const char *name : {"a.png", "b.png"})
        picture(QLatin1String(name));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n\n![b](b.png)\n\n![a](a.png)\n\nEnd\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    layouts->setFigureScale(scrollView, pictureB, 1, 0.5);
    layouts->setFigureScale(scrollView, pictureA, 2, 0.7);
    QCOMPARE(factorAt(tab, 0), 1.0);
    QCOMPARE(factorAt(tab, 2), 0.5);
    QCOMPARE(factorAt(tab, 4), 0.7);

    QTextCursor cursor(tab->document());
    // Text before, and the caption: at once, and after the parse.
    cursor.insertText(QStringLiteral("Some words.\n\n"));
    cursor.setPosition(tab->document()->findBlockByNumber(4).position() + 2);
    cursor.insertText(QStringLiteral("new "));
    QCOMPARE(factorAt(tab, 2), 1.0);
    QCOMPARE(factorAt(tab, 4), 0.5);
    QCOMPARE(factorAt(tab, 6), 0.7);
    tab->file()->markdownModel()->flush();
    QCOMPARE(factorAt(tab, 2), 1.0);
    QCOMPARE(factorAt(tab, 4), 0.5);
    QCOMPARE(factorAt(tab, 6), 0.7);
    // b.png goes to the end, over the second a.png.
    cursor.setPosition(tab->document()->findBlockByNumber(4).position());
    cursor.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor, 2);
    const QString line = cursor.selectedText().replace(QChar::ParagraphSeparator, u'\n');
    cursor.removeSelectedText();
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(u'\n' + line);
    tab->file()->markdownModel()->flush();
    const int last = tab->document()->blockCount() - 3;
    QCOMPARE(tab->document()->findBlockByNumber(last).text(), QStringLiteral("![new b](b.png)"));
    QCOMPARE(factorAt(tab, 2), 1.0);
    QCOMPARE(factorAt(tab, 4), 0.7);
    QCOMPARE(factorAt(tab, last), 0.5);
    // Another a.png above: the ones below count on.
    cursor.setPosition(0);
    cursor.insertText(QStringLiteral("![a](a.png)\n\n"));
    tab->file()->markdownModel()->flush();
    QCOMPARE(factorAt(tab, 0), 1.0);
    QCOMPARE(factorAt(tab, 4), 0.7);
    QCOMPARE(factorAt(tab, 6), 1.0);
    // Undone, everything is as it was.
    while (tab->document()->isUndoAvailable())
        tab->document()->undo();
    tab->file()->markdownModel()->flush();
    QCOMPARE(factorAt(tab, 0), 1.0);
    QCOMPARE(factorAt(tab, 2), 0.5);
    QCOMPARE(factorAt(tab, 4), 0.7);
}

// Text around a picture of another size is still set to both edges, and a new
// size or a new setting makes the block again.
void TestLayouts::aSizedPictureInJustifiedText()
{
    picture(QStringLiteral("a.png"));
    QByteArray words;
    const QList<QByteArray> some{"several", "ordinary", "words", "of", "quite", "different", "lengths", "a", "measurement"};
    for (int i = 0; i < 400; ++i) // (No two lines alike.)
        words += some.at((i * i + i / 9) % some.size()) + ' ';
    Settings::instance().setValue(key::justifyText, QStringLiteral("everywhere"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, document(QStringLiteral("notes.md"), words + "![a](a.png) " + words + "\n"));
    QVERIFY(tab);
    tab->setVisualLocked(true);
    auto *view = static_cast<ProbeView *>(tab->visualView());
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff); // (Its coming changes the width.)
    // How many of the lines with text only end in one place, where most do,
    // read off the picture: 1 is a straight edge.
    const auto straight = [&] {
        const QImage image = view->viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);
        const QRgb paper = image.pixel(2, image.height() / 2);
        QHash<int, int> ends;
        int lines = 0;
        int end = -1;
        for (int y = 0; y < image.height(); ++y) {
            int last = -1;
            for (int x = image.width() - 1; x >= 0 && last < 0; --x) {
                if (qAbs(qGray(image.pixel(x, y)) - qGray(paper)) > 60)
                    last = x;
            }
            if (last < 0 && end >= 0) {
                ++ends[end / 6];
                ++lines;
                end = -1;
            }
            end = qMax(end, last);
        }
        int most = 0;
        for (auto it = ends.cbegin(); it != ends.cend(); ++it)
            most = qMax(most, it.value() + ends.value(it.key() + 1));
        return lines > 5 ? double(most) / lines : -1.0;
    };
    // (factorAt() is for a picture alone in its row.)
    const auto drawn = [&] {
        view->grab();
        const auto figures = view->figuresAtLine(0);
        return figures.empty() || figures[0].rect.width() <= 1 ? -1.0 : double(figures[0].factor);
    };
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    for (const qreal scale : {0.6, 0.2, 0.4}) {
        layouts->setFigureScale(scrollView, pictureA, 1, scale);
        QTRY_COMPARE(drawn(), scale);
        QVERIFY2(straight() > 0.8, qPrintable(QString::number(straight())));
        const qreal justified = view->figuresAtLine(0).at(0).rect.width();
        // The same size without: another render, not the one kept.
        Settings::instance().setValue(key::justifyText, QStringLiteral("off"));
        QTRY_COMPARE(drawn(), scale);
        QCOMPARE(view->figuresAtLine(0).at(0).rect.width(), justified);
        QVERIFY2(straight() < 0.6, qPrintable(QString::number(straight())));
        Settings::instance().setValue(key::justifyText, QStringLiteral("everywhere"));
        QTRY_COMPARE(drawn(), scale);
        QVERIFY2(straight() > 0.8, qPrintable(QString::number(straight())));
    }
}

// Each picture of the same file keeps the size it was given, wherever it is:
// in a section's summary, in the section, in a note box in it and after it,
// with the section open, closed (its pictures not shown) and open again.
void TestLayouts::sizedPicturesInSectionsAndNoteBoxes()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"),
                                  "![a](a.png)\n\n"                                                   // 0
                                  "<details>\n<summary><img src=\"a.png\"> Pictures</summary>\n\n"   // 2
                                  "![a](a.png)\n\n"                                                   // 5
                                  "> [!NOTE]\n> Text ![a](a.png) and ![a](a.png)\n\n"                 // 7
                                  "</details>\n\n"                                                    // 10
                                  "> [!TIP]\n> ![a](a.png)\n\nEnd\n");                                // 12
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    VisualView *view = tab->visualView();
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    const QList<qreal> sizes{0.9, 0.3, 0.6, 0.4, 0.7, 0.5};
    for (int i = 0; i < sizes.size(); ++i)
        layouts->setFigureScale(scrollView, pictureA, i + 1, sizes[i]);
    const auto closed = [&] {
        QVERIFY(view->isFolded(2));
        QCOMPARE(factorAt(tab, 0), 0.9);
        QCOMPARE(factorAt(tab, 2), 0.3);
        QCOMPARE(factorAt(tab, 12), 0.5);
    };
    closed();
    for (int round = 0; round < 2; ++round) {
        QVERIFY(view->setFolded(2, false));
        QCOMPARE(factorAt(tab, 0), 0.9);
        QCOMPARE(factorAt(tab, 2), 0.3);
        QCOMPARE(factorAt(tab, 5), 0.6);
        QCOMPARE(factorAt(tab, 7, 0), 0.4);
        QCOMPARE(factorAt(tab, 7, 1), 0.7);
        QCOMPARE(factorAt(tab, 12), 0.5);
        QVERIFY(view->setFolded(2, true));
        closed();
    }
    // A size changed while it is open is the one it has the next time.
    QVERIFY(view->setFolded(2, false));
    layouts->setFigureScale(scrollView, pictureA, 3, 0.8);
    QCOMPARE(factorAt(tab, 5), 0.8);
    QCOMPARE(factorAt(tab, 7, 0), 0.4);
}

// The one diagram of a diagram file is the same however it is edited.
void TestLayouts::aDiagramFileKeepsItsSize()
{
    const QString path = document(QStringLiteral("flow.mmd"), "graph LR\n  A[Start] --> B[End]\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    tab->file()->readingLayouts()->setFigureScale(scrollView, figures::documentDiagramId(), 1, 0.5);
    QCOMPARE(factorAt(tab, 0), 0.5);
    QTextCursor cursor(tab->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(QStringLiteral("  B --> C[More]\n"));
    tab->file()->markdownModel()->flush();
    QCOMPARE(factorAt(tab, 0), 0.5);
    // For printing it is known by its code, as in a document.
    const FigureScales scales = tab->visualView()->figureScales();
    QCOMPARE(scales.size(), 1);
    QCOMPARE(scales.cbegin().key(), tab->visualView()->figuresAtLine(0).at(0).id);
}

void TestLayouts::twoTabsAndWindowsShareTheLayouts()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    MainWindow *window = makeWindow();
    MainWindow *other = makeWindow();
    DocumentTab *first = open(window, path);
    QVERIFY(first);
    DocumentTab *second = open(other, path);
    QVERIFY(second && second != first);
    QCOMPARE(second->file(), first->file());
    QCOMPARE(factorAt(first, 0), 1.0);
    QCOMPARE(factorAt(second, 0), 1.0);
    first->file()->readingLayouts()->setFigureScale(scrollView, pictureA, 1, 0.5);
    QCOMPARE(factorAt(second, 0), 0.5);
    QCOMPARE(factorAt(first, 0), 0.5);
    // One in columns has the columns' sizes, the other Scroll's.
    second->setColumns(true);
    second->setReadColumns(2);
    second->file()->readingLayouts()->setFigureScale(second->layoutView(), pictureA, 1, 0.9);
    QCOMPARE(factorAt(second, 0), 0.9);
    QCOMPARE(factorAt(first, 0), 0.5);
    // Changed by another program: on return to the window (as the document is).
    {
        ReadingLayouts elsewhere;
        QVERIFY(first->file()->readingLayouts()->flush());
        elsewhere.setFolder(layouts::folderFor(path));
        elsewhere.setFigureScale(scrollView, pictureA, 1, 0.4);
        QVERIFY(elsewhere.flush());
    }
    QEvent back(QEvent::WindowActivate);
    QApplication::sendEvent(window, &back);
    QCOMPARE(factorAt(first, 0), 0.4);
    QCOMPARE(factorAt(second, 0), 0.9);
    // One tab gone, the other goes on.
    delete other;
    first->file()->readingLayouts()->setFigureScale(scrollView, pictureA, 1, 0.6);
    QCOMPARE(factorAt(first, 0), 0.6);
}

void TestLayouts::untitledIsKeptWithTheFirstSave()
{
    picture(QStringLiteral("a.png"));
    MainWindow *window = makeWindow();
    auto *tab = new DocumentTab(TextFile::create());
    window->adoptTab(tab);
    QTextCursor(tab->document()).insertText(QStringLiteral("![a](a.png)\n"));
    tab->file()->readingLayouts()->setFigureScale(scrollView, pictureA, 1, 0.5);
    QTest::qWait(ReadingLayouts::saveDelayMs + 200);
    QCOMPARE(everythingIn(m_dir->path()), QStringList{QStringLiteral("a.png")});
    const QString path = m_dir->filePath(QStringLiteral("new.md"));
    QVERIFY(tab->save(path));
    QTRY_VERIFY_WITH_TIMEOUT(tab->file()->readingLayouts()->isSaved(), 8000);
    ReadingLayouts again;
    again.setFolder(layouts::folderFor(path));
    QCOMPARE(sizeIn(again, scrollView, pictureA), 0.5);
}

void TestLayouts::saveAsTakesTheLayoutsAlong()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    const QString plain = m_dir->filePath(QStringLiteral("copy.md"));
    const QString own = m_dir->filePath(QStringLiteral("own.md"));
    {
        ReadingLayouts there;
        there.setFolder(layouts::folderFor(own));
        there.setFigureScale(oneColumn, pictureA, 1, 0.9);
    }
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *mine = tab->file()->readingLayouts();
    mine->setFigureScale(scrollView, pictureA, 1, 0.5);
    QVERIFY(mine->saveAs(QStringLiteral("Beamer"), scrollView, 2, 60));
    QVERIFY(tab->save(plain));
    QVERIFY(mine->flush());
    QCOMPARE(factorAt(tab, 0), 0.5);
    const QStringList files{QStringLiteral("reading"), QStringLiteral("reading/Beamer.json"), QStringLiteral("reading/scroll.json")};
    QCOMPARE(everythingIn(layouts::folderFor(plain)), files);
    QCOMPARE(everythingIn(layouts::folderFor(path)), files); // The old document keeps its own.
    // A name with layouts of its own: those.
    QVERIFY(tab->save(own));
    QVERIFY(mine->flush());
    QCOMPARE(factorAt(tab, 0), 0.9);
    QCOMPARE(mine->layouts().size(), 1);
    QCOMPARE(everythingIn(layouts::folderFor(own)), (QStringList{QStringLiteral("reading"), QStringLiteral("reading/1 column.json")}));
    // What is changed now is this one's.
    mine->setFigureScale(scrollView, pictureA, 1, 0.2);
    QVERIFY(mine->flush());
    ReadingLayouts again;
    again.setFolder(layouts::folderFor(plain));
    QCOMPARE(sizeIn(again, scrollView, pictureA), 0.5);
}

void TestLayouts::aNamedLayoutBringsAllBack()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    tab->setColumns(true);
    tab->setReadColumns(2);
    tab->setReadChars(50);
    layouts->setFigureScale(tab->layoutView(), pictureA, 1, 0.5);
    QVERIFY(tab->saveLayoutAs(QStringLiteral(" On  the train ")));
    QCOMPARE(tab->layoutName(), QStringLiteral("On the train"));
    layouts->setFigureScale(tab->layoutView(), pictureA, 1, 0.8);
    tab->setReadChars(55); // (Kept in it, as a size is.)

    // Another number of columns is another view.
    tab->setReadColumns(1);
    QVERIFY(tab->layoutName().isEmpty());
    QCOMPARE(tab->layoutView(), oneColumn);
    tab->setReadChars(80);
    QCOMPARE(factorAt(tab, 0), 0.5);
    tab->setReadColumns(2);
    QVERIFY(tab->layoutName().isEmpty());
    QCOMPARE(factorAt(tab, 0), 0.5); // Two columns' own.
    tab->setColumns(false);

    QVERIFY(!tab->useLayout({0, QStringLiteral("None such")}));
    QVERIFY(tab->useLayout({0, QStringLiteral("on the train")}));
    QCOMPARE(tab->layoutName(), QStringLiteral("On the train"));
    QVERIFY(tab->isReadMode());
    QCOMPARE(tab->readColumns(), 2);
    QCOMPARE(tab->readChars(), 55);
    QCOMPARE(factorAt(tab, 0), 0.8);
    // A second view of it shows the same, and follows a new name.
    DocumentTab *second = tab->openAnotherView();
    window->adoptTab(second);
    QCOMPARE(second->layoutName(), QStringLiteral("On the train"));
    QVERIFY(layouts->rename(QStringLiteral("On the train"), QStringLiteral("Bus")));
    QCOMPARE(tab->layoutName(), QStringLiteral("Bus"));
    QCOMPARE(second->layoutName(), QStringLiteral("Bus"));
    // Its file taken away by another program: the columns stay.
    QVERIFY(layouts->flush());
    QVERIFY(QFile::remove(path + QStringLiteral(".layout/reading/Bus.json")));
    layouts->refresh();
    QVERIFY(tab->layoutName().isEmpty());
    QVERIFY(tab->isReadMode());
}

void TestLayouts::theStatusBarSaysItOnce()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    QVERIFY(put(path + QStringLiteral(".layout"), "A file of the user's.")); // (On every system.)
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    DocumentTab *second = tab->openAnotherView();
    window->adoptTab(second);
    int said = 0;
    const QObject here; // (Nothing is counted once this is over.)
    connect(window->statusBar(), &QStatusBar::messageChanged, &here, [&](const QString &message) {
        said += message.contains(QStringLiteral("notes.md")) && message.contains(QStringLiteral("reading layouts"));
    });
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    layouts->setFigureScale(scrollView, pictureA, 1, 0.5);
    QTRY_COMPARE_WITH_TIMEOUT(said, 1, 8000);
    QVERIFY(!QApplication::activeModalWidget());
    layouts->setFigureScale(scrollView, pictureA, 1, 0.6);
    QVERIFY(!layouts->flush());
    QCOMPARE(said, 1);
    QCOMPARE(sizeIn(*layouts, scrollView, pictureA), 0.6);
    QCOMPARE(bytesOf(path + QStringLiteral(".layout")), QByteArray("A file of the user's."));
}

// ---------------------------------------------------------------------------
// The menu

namespace {

QMenu *layoutMenu(MainWindow *window)
{
    for (QAction *top : window->menuBar()->actions()) {
        for (QAction *action : top->menu() ? top->menu()->actions() : QList<QAction *>()) {
            if (action->menu() && action->text() == QStringLiteral("Reading Layout")) {
                Q_EMIT action->menu()->aboutToShow();
                return action->menu();
            }
        }
    }
    return nullptr;
}

// "*2 Columns|changed today", "-" ...: a check mark, "(...)" for a grey one.
QStringList itemsOf(QMenu *menu)
{
    QStringList items;
    for (const QAction *action : menu->actions()) {
        QString text = action->isSeparator() ? QStringLiteral("-") : action->text().replace(u'\t', u'|');
        if (action->isChecked())
            text.prepend(u'*');
        items << (action->isEnabled() || action->isSeparator() ? text : u'(' + text + u')');
    }
    return items;
}

QAction *itemOf(QMenu *menu, const QString &start)
{
    for (QAction *action : menu->actions()) {
        if (action->text().startsWith(start))
            return action;
    }
    return nullptr;
}

// Types a name in the dialog the action opens, and says whether it would do.
bool answerName(QAction *action, const QString &name, QString *note = nullptr, QString *start = nullptr)
{
    bool could = false;
    QTimer::singleShot(0, qApp, [&] {
        QWidget *dialog = QApplication::activeModalWidget();
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("LayoutName"));
        if (start)
            *start = edit->text();
        edit->setText(name);
        if (note)
            *note = dialog->findChild<QLabel *>(QStringLiteral("LayoutNameNote"))->text();
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        could = buttons->button(QDialogButtonBox::Ok)->isEnabled();
        buttons->button(could ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
    });
    action->trigger();
    return could;
}

// Answers the message boxes the action brings up, in turn, and returns their texts.
QStringList answerBoxes(QAction *action, QList<QMessageBox::StandardButton> answers, QString *defaultButton = nullptr)
{
    QStringList said;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, qApp, [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box)
            return;
        said << box->text() + u'|' + box->informativeText();
        if (defaultButton && said.size() == 1)
            *defaultButton = box->defaultButton()->text().remove(u'&');
        const QMessageBox::StandardButton answer = answers.isEmpty() ? QMessageBox::NoButton : answers.takeFirst();
        if (QAbstractButton *button = box->button(answer)) {
            button->click();
            return;
        }
        for (QAbstractButton *button : box->buttons()) { // (NoButton: the one of our own.)
            if (box->standardButton(button) == QMessageBox::NoButton)
                return button->click();
        }
        box->reject();
    });
    timer.start(20);
    action->trigger();
    return said;
}

} // namespace

void TestLayouts::menuShowsTheLayouts()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    QMenu *menu = layoutMenu(window);
    QVERIFY(menu);
    QVERIFY(menu->menuAction()->isEnabled());
    // Nothing set yet: the view on screen, and nothing to forget.
    QCOMPARE(itemsOf(menu), (QStringList{QStringLiteral("*Scroll"), QStringLiteral("-"), QStringLiteral("Save &As…"), QStringLiteral("(&Rename…)"),
                                         QStringLiteral("(&Delete…)"), QStringLiteral("(&Forget Changes: Picture Sizes and Groups in Scroll)")}));
    layouts->setFigureScale(oneColumn, pictureA, 1, 0.5);
    QVERIFY(layouts->saveAs(QStringLiteral("R&D"), oneColumn, 2, 50));
    tab->setColumns(true);
    tab->setReadColumns(2);
    menu = layoutMenu(window);
    QCOMPARE(itemsOf(menu),
             (QStringList{QStringLiteral("1 Column|changed today"), QStringLiteral("*2 Columns|as in 1 Column"), QStringLiteral("-"),
                          QStringLiteral("R&&D|changed today"), QStringLiteral("-"), QStringLiteral("Save &As…"), QStringLiteral("(&Rename…)"),
                          QStringLiteral("(&Delete…)"), QStringLiteral("&Forget Changes: Picture Sizes and Groups in 2 Columns")}));
    // Choosing one shows it.
    itemOf(menu, QStringLiteral("1 Column"))->trigger();
    QCOMPARE(tab->layoutView(), oneColumn);
    QCOMPARE(tab->readColumns(), 1);
    itemOf(layoutMenu(window), QStringLiteral("R&&D"))->trigger();
    QCOMPARE(tab->layoutName(), QStringLiteral("R&D"));
    QCOMPARE(tab->columnsShownCount(), 2);
    QCOMPARE(tab->readChars(), 50);
    menu = layoutMenu(window);
    QVERIFY(itemsOf(menu).contains(QStringLiteral("*R&&D|changed today")));
    QVERIFY(itemsOf(menu).contains(QStringLiteral("&Rename…")));
    QVERIFY(itemsOf(menu).contains(QStringLiteral("&Delete…")));
    QCOMPARE(itemsOf(menu).last(), QStringLiteral("&Forget Changes: Picture Sizes and Groups in “R&&D”"));
}

void TestLayouts::menuKeepsRenamesAndForgets()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    tab->setColumns(true);
    tab->setReadColumns(2);
    layouts->setFigureScale(twoColumns, pictureA, 1, 0.5);
    QString note;
    QVERIFY(!answerName(itemOf(layoutMenu(window), QStringLiteral("Save &As")), QStringLiteral("   ")));
    QVERIFY(answerName(itemOf(layoutMenu(window), QStringLiteral("Save &As")), QStringLiteral("Train/Bus"), &note));
    QCOMPARE(note, QStringLiteral("Keeps the number of columns, their width, and the sizes and arrangement of the pictures."));
    QCOMPARE(tab->layoutName(), QStringLiteral("Train/Bus"));
    QVERIFY(layouts->flush());
    QVERIFY(QFileInfo::exists(path + QStringLiteral(".layout/reading/Train_Bus.json")));
    QVERIFY(!answerName(itemOf(layoutMenu(window), QStringLiteral("Save &As")), QStringLiteral("train/bus"), &note));
    QCOMPARE(note, QStringLiteral("There is a layout with this name already."));
    QString start;
    QVERIFY(answerName(itemOf(layoutMenu(window), QStringLiteral("&Rename")), QStringLiteral("Tram"), nullptr, &start));
    QCOMPARE(start, QStringLiteral("Train/Bus"));
    QCOMPARE(tab->layoutName(), QStringLiteral("Tram"));
    // Its sizes go, the two columns' stay.
    QCOMPARE(factorAt(tab, 0), 0.5);
    itemOf(layoutMenu(window), QStringLiteral("&Forget"))->trigger();
    QCOMPARE(factorAt(tab, 0), 1.0);
    QVERIFY(!itemOf(layoutMenu(window), QStringLiteral("&Forget"))->isEnabled());
    itemOf(layoutMenu(window), QStringLiteral("2 Columns"))->trigger();
    QCOMPARE(factorAt(tab, 0), 0.5);
    itemOf(layoutMenu(window), QStringLiteral("&Forget"))->trigger();
    QCOMPARE(factorAt(tab, 0), 1.0);
    QCOMPARE(layouts->layouts().size(), 1);
}

void TestLayouts::menuDeletesTheNamedLayoutInUse()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    MainWindow *window = makeWindow();
    MainWindow *other = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    DocumentTab *second = open(other, path);
    QVERIFY(second);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    QVERIFY(!itemOf(layoutMenu(window), QStringLiteral("&Delete"))->isEnabled());
    for (DocumentTab *t : {tab, second}) {
        t->setColumns(true);
        t->setReadColumns(2);
        t->setReadChars(50);
        QTRY_COMPARE(t->columnsShownCount(), 2);
    }
    layouts->setFigureScale(twoColumns, pictureA, 1, 0.5);
    const QString name = QStringLiteral("<b>R&D</b>");
    QVERIFY(tab->saveLayoutAs(name));
    tab->setReadChars(55);
    layouts->setFigureScale(tab->layoutView(), pictureA, 1, 0.8);
    QVERIFY(second->useLayout({0, name}));
    QCOMPARE(factorAt(second, 0), 0.8);
    QVERIFY(layouts->flush());
    QCOMPARE(everythingIn(path + QStringLiteral(".layout")).size(), 3);

    // Cancel, the default, changes nothing.
    QString first;
    QCOMPARE(answerBoxes(itemOf(layoutMenu(window), QStringLiteral("&Delete")), {QMessageBox::Cancel}, &first),
             QStringList{QStringLiteral("Delete the reading layout “<b>R&D</b>”?|Its picture sizes and groups are lost. This cannot be undone.")});
    QCOMPARE(first, QStringLiteral("Cancel"));
    QCOMPARE(tab->layoutName(), name);
    QCOMPARE(everythingIn(path + QStringLiteral(".layout")).size(), 3);

    QCOMPARE(answerBoxes(itemOf(layoutMenu(window), QStringLiteral("&Delete")), {}).size(), 1);
    QVERIFY(!layouts->hasName(name));
    for (DocumentTab *t : {tab, second}) {
        QVERIFY(t->layoutName().isEmpty());
        QVERIFY(t->isReadMode());
        QCOMPARE(t->layoutView(), twoColumns);
        QCOMPARE(t->readColumns(), 2);
        QCOMPARE(t->readChars(), 55);
        QCOMPARE(factorAt(t, 0), 0.5);
    }
    QCOMPARE(everythingIn(path + QStringLiteral(".layout")),
             (QStringList{QStringLiteral("reading"), QStringLiteral("reading/2 columns.json")}));
    QVERIFY(!itemOf(layoutMenu(window), QStringLiteral("&Delete"))->isEnabled());
    // It does not come back.
    QVERIFY(layouts->flush());
    layouts->refresh();
    QVERIFY(!layouts->hasName(name));
}

void TestLayouts::menuSaysWhyALayoutCannotBeDeleted()
{
    picture(QStringLiteral("a.png"));
    const QString path = document(QStringLiteral("notes.md"), "![a](a.png)\n");
    const QString file = path + QStringLiteral(".layout/reading/Train.json");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    layouts->setFigureScale(scrollView, pictureA, 1, 0.5);
    QVERIFY(tab->saveLayoutAs(QStringLiteral("Train")));
    QVERIFY(layouts->flush());
    const QByteArray bytes = bytesOf(file);
    // (The menu opens, then the file breaks: on every system.)
    QAction *remove = itemOf(layoutMenu(window), QStringLiteral("&Delete"));
    QVERIFY(put(file, "{ half"));
    const QStringList said = answerBoxes(remove, {QMessageBox::NoButton, QMessageBox::Ok});
    QCOMPARE(said.size(), 2);
    QVERIFY2(said.at(1).startsWith(QStringLiteral("Could not delete “Train”:\n")), qPrintable(said.at(1)));
    QCOMPARE(tab->layoutName(), QStringLiteral("Train"));
    QCOMPARE(factorAt(tab, 0), 0.5);
    QCOMPARE(bytesOf(file), QByteArray("{ half"));
#ifdef Q_OS_UNIX
    if (::geteuid() != 0) {
        QVERIFY(put(file, bytes));
        const QString part = QFileInfo(file).path();
        const QFile::Permissions was = QFile::permissions(part);
        QVERIFY(QFile::setPermissions(part, QFile::ReadOwner | QFile::ExeOwner));
        const auto restore = qScopeGuard([&] { QFile::setPermissions(part, was); });
        QCOMPARE(answerBoxes(itemOf(layoutMenu(window), QStringLiteral("&Delete")), {QMessageBox::NoButton, QMessageBox::Ok}).size(), 2);
        QCOMPARE(tab->layoutName(), QStringLiteral("Train"));
        QVERIFY(QFileInfo::exists(file));
    }
#endif
}

void TestLayouts::menuIsGreyWhereItCannotApply()
{
    picture(QStringLiteral("a.png"));
    MainWindow *window = makeWindow();
    QVERIFY(!layoutMenu(window)->menuAction()->isEnabled()); // Nothing open.
    DocumentTab *tab = open(window, document(QStringLiteral("notes.md"), "![a](a.png)\n"));
    QVERIFY(tab);
    QVERIFY(layoutMenu(window)->menuAction()->isEnabled());
    tab->file()->readingLayouts()->setFigureScale(twoColumns, pictureA, 1, 0.5);
    // Beside the source there are no columns.
    tab->setViewMode(Mode::SourceVisual);
    QVERIFY(layoutMenu(window)->menuAction()->isEnabled());
    QVERIFY(itemsOf(layoutMenu(window)).contains(QStringLiteral("(2 Columns|changed today)")));
    tab->setViewMode(Mode::Source);
    QVERIFY(!layoutMenu(window)->menuAction()->isEnabled());
    QVERIFY(window->openFile(document(QStringLiteral("plain.txt"), "text\n")));
    QVERIFY(!layoutMenu(window)->menuAction()->isEnabled());
}

// ---------------------------------------------------------------------------
// The records of prints

namespace {

print::PrintSettings settingsWith(int fontSize)
{
    print::PrintSettings settings;
    settings.fontSize = fontSize;
    return settings;
}

} // namespace

void TestLayouts::printsAreRecorded()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const print::PrintRecords records(path);
    QVERIFY(records.list().isEmpty());
    QVERIFY(!QFileInfo::exists(layouts::folderFor(path)));
    const QDateTime first(QDate(2026, 12, 28), QTime(3, 15, 20));
    QCOMPARE(records.add(settingsWith(11), first), QStringLiteral("2026-12-28 03.15.json"));
    // In the same minute: with the seconds; in the same second: a number.
    QCOMPARE(records.add(settingsWith(12), first.addSecs(10)), QStringLiteral("2026-12-28 03.15.30.json"));
    QCOMPARE(records.add(settingsWith(13), first.addSecs(10)), QStringLiteral("2026-12-28 03.15.30 (2).json"));
    QCOMPARE(records.add(settingsWith(14), first.addSecs(-60)), QStringLiteral("2026-12-28 03.14.json"));
    const QList<print::PrintRecord> list = records.list();
    QCOMPARE(list.size(), 4);
    QCOMPARE(list.last().settings.fontSize, 14); // Newest first.
    QCOMPARE(list.at(2).name, QStringLiteral("2026-12-28 03.15"));
    QCOMPARE(list.at(2).shownName(), QStringLiteral("2026-12-28 03.15"));
    QCOMPARE(list.at(2).printed, first);
    QCOMPARE(list.at(2).lastPrinted, first);
    QVERIFY(!list.at(2).old);
    const auto one = records.read(QStringLiteral("2026-12-28 03.15.30.json"));
    QVERIFY(one);
    QCOMPARE(one->settings, settingsWith(12));
    QVERIFY(!records.read(QStringLiteral("../notes.md")));
    // The layouts are another matter.
    ReadingLayouts mine;
    mine.setFolder(layouts::folderFor(path));
    QVERIFY(mine.layouts().isEmpty());
}

void TestLayouts::anEqualPrintIsTheSameRecord()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const print::PrintRecords records(path);
    const QDateTime first(QDate(2026, 12, 28), QTime(3, 15));
    const QString file = records.add(settingsWith(11), first);
    QVERIFY(!records.add(settingsWith(12), first.addDays(1)).isEmpty());
    QCOMPARE(records.rename(file, QStringLiteral("Handout")), QStringLiteral("Handout.json"));
    QCOMPARE(records.add(settingsWith(11), first.addDays(2)), QStringLiteral("Handout.json"));
    const QList<print::PrintRecord> list = records.list();
    QCOMPARE(list.size(), 2);
    QCOMPARE(list.first().alias, QStringLiteral("Handout"));
    QCOMPARE(list.first().printed, first);
    QCOMPARE(list.first().lastPrinted, first.addDays(2));
}

void TestLayouts::recordsKnowTheirPages()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const print::PrintRecords records(path);
    const QDateTime first(QDate(2026, 12, 28), QTime(3, 15));
    const QString file = records.add(settingsWith(11), first, nullptr, 4);
    QCOMPARE(records.read(file)->pages, 4);
    // The same again, of a longer document; and not known.
    QCOMPARE(records.add(settingsWith(11), first.addDays(1), nullptr, 5), file);
    QCOMPARE(records.read(file)->pages, 5);
    QCOMPARE(records.add(settingsWith(11), first.addDays(2)), file);
    QCOMPARE(records.read(file)->pages, 0);
}

// Only the newest records without a name stay. Named ones, old files, a newer
// version's and what is not a record are never taken away.
void TestLayouts::theOldestUnnamedRecordsGo()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const QString part = layouts::partPath(layouts::folderFor(path), Part::Printing);
    const print::PrintRecords records(path);
    const QString old = path + QStringLiteral(".v0.vnprint");
    QVERIFY(print::writeSettingsFile(old, settingsWith(5)));
    const QDateTime first(QDate(2026, 1, 1), QTime(12, 0));
    const QString named = records.rename(records.add(settingsWith(20), first), QStringLiteral("Handout"));
    const QString newer = records.add(settingsWith(21), first.addSecs(60));
    QJsonObject json = jsonOf(part + u'/' + newer);
    json.insert(QStringLiteral("version"), print::PrintRecords::version + 1);
    QVERIFY(put(part + u'/' + newer, QJsonDocument(json).toJson()));
    QVERIFY(put(part + QStringLiteral("/theirs.json"), "{\"format\": \"another\"}"));
    const int most = int(print::PrintRecords::mostUnnamed);
    QStringList files;
    for (int i = 0; i < most; ++i)
        files.append(records.add(settingsWith(30 + i), first.addDays(1 + i)));
    QCOMPARE(records.list().size(), most + 3);
    // The first printed again: it is the newest now, and nothing goes.
    QCOMPARE(records.add(settingsWith(30), first.addDays(200)), files.at(0));
    QCOMPARE(records.list().size(), most + 3);
    // One more: the oldest without a name goes.
    QVERIFY(!records.add(settingsWith(10), first.addDays(201)).isEmpty());
    QCOMPARE(records.list().size(), most + 3);
    QVERIFY(!records.read(files.at(1)));
    for (const QString &file : {files.at(0), files.at(2), named, newer})
        QVERIFY2(records.read(file), qPrintable(file));
    QVERIFY(QFileInfo::exists(old));
    QVERIFY(QFileInfo::exists(part + QStringLiteral("/theirs.json")));
    // A clock set back: the one just printed stays all the same.
    const QString back = records.add(settingsWith(12), first.addYears(-1));
    QVERIFY(records.read(back));
    QCOMPARE(records.list().size(), most + 3);
}

void TestLayouts::recordsAreRenamedAndRemoved()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const QString part = layouts::partPath(layouts::folderFor(path), Part::Printing);
    const print::PrintRecords records(path);
    const QDateTime first(QDate(2026, 12, 28), QTime(3, 15));
    QString file = records.add(settingsWith(11), first);
    file = records.rename(file, QStringLiteral("A4: both sides?"));
    QCOMPARE(file, QStringLiteral("A4_ both sides_.json"));
    QCOMPARE(records.read(file)->shownName(), QStringLiteral("A4: both sides?"));
    // Its date's name stays its own: the next of that minute has another.
    QCOMPARE(records.add(settingsWith(12), first), QStringLiteral("2026-12-28 03.15.00.json"));
    // Two may have one name; their files not.
    QCOMPARE(records.rename(QStringLiteral("2026-12-28 03.15.00.json"), QStringLiteral("A4: both sides?")),
             QStringLiteral("A4_ both sides_ (2).json"));
    QCOMPARE(records.rename(file, QString()), QStringLiteral("2026-12-28 03.15.json"));
    QVERIFY(records.read(QStringLiteral("2026-12-28 03.15.json"))->alias.isEmpty());
    // What is in a record and not known here stays.
    QJsonObject json = jsonOf(part + QStringLiteral("/2026-12-28 03.15.json"));
    json.insert(QStringLiteral("copies"), 3);
    QVERIFY(put(part + QStringLiteral("/2026-12-28 03.15.json"), QJsonDocument(json).toJson()));
    QVERIFY(!records.add(settingsWith(11), first.addDays(1)).isEmpty());
    QCOMPARE(jsonOf(part + QStringLiteral("/2026-12-28 03.15.json")).value(QStringLiteral("copies")).toInt(), 3);

    QVERIFY(put(part + QStringLiteral("/theirs.json"), "{\"format\": \"another\"}"));
    QVERIFY(put(part + QStringLiteral("/broken.json"), "{"));
    QString error;
    for (const char *other : {"theirs.json", "broken.json", "none.json"}) {
        error.clear();
        QVERIFY(!records.remove(QLatin1String(other), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(records.rename(QLatin1String(other), QStringLiteral("x")).isEmpty());
    }
    QVERIFY(records.remove(QStringLiteral("2026-12-28 03.15.json")));
    QCOMPARE(records.list().size(), 1);
    QVERIFY(records.remove(records.list().first().file));
    QCOMPARE(everythingIn(part), (QStringList{QStringLiteral("broken.json"), QStringLiteral("theirs.json")}));
}

void TestLayouts::oldSettingsFilesAreListedAndLeftAlone()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const QString old = path + QStringLiteral(".v3.vnprint");
    QVERIFY(print::writeSettingsFile(old, settingsWith(13)));
    QVERIFY(put(path + QStringLiteral(".v4.vnprint"), "broken"));
    {
        QFile file(old);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime(QDate(2026, 1, 2), QTime(3, 4)), QFileDevice::FileModificationTime));
    }
    const QByteArray bytes = bytesOf(old);
    const print::PrintRecords records(path);
    QVERIFY(!records.add(settingsWith(11), QDateTime(QDate(2025, 1, 1), QTime(0, 0))).isEmpty());
    // The same settings again: a record of its own, the file as it was.
    QVERIFY(!records.add(settingsWith(13), QDateTime(QDate(2026, 12, 1), QTime(0, 0))).isEmpty());
    const QList<print::PrintRecord> list = records.list();
    QCOMPARE(list.size(), 3);
    const print::PrintRecord &record = list.at(1);
    QVERIFY(record.old);
    QCOMPARE(record.file, QStringLiteral("notes.md.v3.vnprint"));
    QCOMPARE(record.settings, settingsWith(13));
    QCOMPARE(record.lastPrinted, QDateTime(QDate(2026, 1, 2), QTime(3, 4)));
    QVERIFY(records.read(record.file));
    QVERIFY(!records.remove(record.file));
    QVERIFY(records.rename(record.file, QStringLiteral("x")).isEmpty());
    QCOMPARE(bytesOf(old), bytes);
    QCOMPARE(bytesOf(path + QStringLiteral(".v4.vnprint")), QByteArray("broken"));
}

void TestLayouts::aPrintRecordSaysNothingOfTheComputer()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    print::PrintSettings settings;
    settings.header = QStringLiteral("filePath"); // (Which one, not what it says.)
    settings.paper = QStringLiteral("A4");
    const QString file = print::PrintRecords(path).add(settings);
    const QByteArray bytes = bytesOf(layouts::partPath(layouts::folderFor(path), Part::Printing) + u'/' + file);
    QVERIFY(!bytes.isEmpty());
    QVERIFY(!bytes.contains(m_dir->path().toUtf8()));
    QVERIFY(!bytes.contains(QDir::homePath().toUtf8()));
    QCOMPARE(jsonOf(layouts::partPath(layouts::folderFor(path), Part::Printing) + u'/' + file).keys(),
             (QStringList{QStringLiteral("format"), QStringLiteral("lastPrinted"), QStringLiteral("name"), QStringLiteral("printed"),
                          QStringLiteral("settings"), QStringLiteral("version")}));
}

void TestLayouts::recordsGoAlongWithSaveAs()
{
    const QString path = document(QStringLiteral("notes.md"), "# a\n");
    const QString copy = m_dir->filePath(QStringLiteral("copy.md"));
    const print::PrintRecords records(path);
    const QString file = records.add(settingsWith(12));
    QVERIFY(records.rename(file, QStringLiteral("Handout")) == QStringLiteral("Handout.json"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path);
    QVERIFY(tab);
    QVERIFY(tab->save(copy));
    QVERIFY(tab->file()->readingLayouts()->flush());
    QList<print::PrintRecord> list = print::PrintRecords(copy).list();
    QCOMPARE(list.size(), 1);
    QCOMPARE(list.first().alias, QStringLiteral("Handout"));
    QCOMPARE(records.list().size(), 1);
    // Not over those of a name that has some.
    const QString own = m_dir->filePath(QStringLiteral("own.md"));
    QVERIFY(!print::PrintRecords(own).add(settingsWith(14)).isEmpty());
    QVERIFY(tab->save(own));
    QVERIFY(tab->file()->readingLayouts()->flush());
    list = print::PrintRecords(own).list();
    QCOMPARE(list.size(), 1);
    QCOMPARE(list.first().settings.fontSize, 14);
}

QTEST_MAIN(TestLayouts)
#include "test_layouts.moc"
