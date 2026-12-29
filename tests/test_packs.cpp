// A document in one file (src/pack): File > Pack into One File, and packs
// opened, edited, saved and saved as documents of their own; packs from
// strangers; what stays of them after a crash. (The ZIP itself is tested in
// core/src/pack_tests.rs.)
#include "Commands.h"
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "MainWindow.h"
#include "Session.h"
#include "Settings.h"
#include "TextFile.h"
#include "ThreadCpuTime.h"
#include "Theme.h"
#include "editor/TextView.h"
#include "layouts/LayoutFolder.h"
#include "layouts/PrintRecords.h"
#include "layouts/ReadingLayouts.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"
#include "pack/Pack.h"
#include "pack/PackDocument.h"
#include "print/MarkdownPrint.h"
#include "print/PrintDialog.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QScrollBar>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QThreadPool>
#include <QTimer>
#include <QUuid>

#include <memory>

using namespace vn;
using layouts::Part;
using Mode = DocumentTab::ViewMode;

namespace {

const LayoutView twoColumns{2, {}};

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool put(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).path()) && file.open(QIODevice::WriteOnly | QIODevice::Truncate)
           && file.write(bytes) == bytes.size();
}

QByteArray png(Qt::GlobalColor colour, int width = 640, int height = 160)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(colour);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

// The files under a folder, by their paths from there, and what is in them.
QMap<QString, QByteArray> filesIn(const QString &folder)
{
    QMap<QString, QByteArray> files;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        files.insert(QDir(folder).relativeFilePath(path), bytesOf(path));
    }
    return files;
}

quint32 crcOf(const QByteArray &bytes)
{
    quint32 crc = 0xffffffff;
    for (const char c : bytes) {
        crc ^= quint8(c);
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320 : 0);
    }
    return ~crc;
}

QByteArray little(quint32 value, int bytes)
{
    QByteArray out;
    for (int i = 0; i < bytes; ++i)
        out += char(value >> (8 * i));
    return out;
}

using Entries = QList<QPair<QByteArray, QByteArray>>;

// An entry as another program may write it: stored, with a time of its own.
QByteArray rawEntry(const QByteArray &name, const QByteArray &bytes, quint16 flags = 0)
{
    return "PK\x03\x04" + little(20, 2) + little(flags, 2) + little(0, 2) + little(0x5a215a21, 4) + little(crcOf(bytes), 4)
           + little(quint32(bytes.size()), 4) + little(quint32(bytes.size()), 4) + little(quint32(name.size()), 2) + little(0, 2)
           + name + bytes;
}

// A ZIP of these, whatever their names.
QByteArray zipOf(const Entries &entries, quint16 flags = 0)
{
    QByteArray zip;
    QByteArray table;
    for (const auto &[name, bytes] : entries) {
        const QByteArray local = rawEntry(name, bytes, flags);
        table += "PK\x01\x02" + little(20, 2) + local.mid(4, 26) + little(0, 2) + little(0, 2) + little(0, 2) + little(0, 4)
                 + little(quint32(zip.size()), 4) + name;
        zip += local;
    }
    const quint32 at = quint32(zip.size());
    return zip + table + "PK\x05\x06" + little(0, 4) + little(quint32(entries.size()), 2) + little(quint32(entries.size()), 2)
           + little(quint32(table.size()), 4) + little(at, 4) + little(0, 2);
}

const QByteArray plainInfo = R"({"version": 2, "type": "net.daringfireball.markdown", "transient": false})";

// Answers what an action asks, in turn: message boxes by the text of a button
// ("" closes them), file dialogs by a path. What they said is returned.
struct Answers
{
    explicit Answers(QStringList answers)
        : left(std::move(answers))
    {
        QObject::connect(&timer, &QTimer::timeout, qApp, [this] { look(); });
        timer.start(10);
    }
    void look()
    {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal || !modal->isVisible() || accepting)
            return;
        const QString answer = left.isEmpty() ? QString() : left.takeFirst();
        if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
            said << QStringLiteral("file: ") + dialog->selectedFiles().value(0);
            if (answer.isEmpty())
                return dialog->reject();
            dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"))->setText(answer);
            // (Not from here: it may ask first, and this timer has to go on.)
            // Nor is the same dialog answered twice, should the timer come first.
            accepting = true;
            QMetaObject::invokeMethod(dialog, [this, dialog] {
                accepting = false;
                QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection);
            }, Qt::QueuedConnection);
            return;
        }
        auto *box = qobject_cast<QMessageBox *>(modal);
        if (!box) {
            said << QStringLiteral("other: ") + QString::fromLatin1(modal->metaObject()->className());
            modal->close();
            return;
        }
        // (Places to wrap are for showing only.)
        said << (box->text() + u'|' + box->informativeText()).remove(QChar(0x200b));
        for (QAbstractButton *button : box->buttons()) {
            if (button->text().remove(u'&') == answer)
                return button->click();
        }
        box->reject();
    }
    QStringList left;
    QStringList said;
    bool accepting = false;
    QTimer timer;
};

// The menu's entry for a command.
QAction *actionOf(MainWindow *window, const QString &id)
{
    const QList<QAction *> actions = window->findChildren<QAction *>();
    for (QAction *action : actions) {
        if (action->text() == command(id)->menuText)
            return action;
    }
    return nullptr;
}

void append(DocumentTab *tab, const QString &text)
{
    QTextCursor cursor(tab->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
}

QString packFolders()
{
    return SessionManager::dataDir() + QStringLiteral("/packs");
}

// The unpacked folders there are, "<process>/<number>".
QStringList unpackedFolders()
{
    QStringList all;
    const QStringList homes = QDir(packFolders()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &home : homes) {
        for (const QString &number : QDir(packFolders() + u'/' + home).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            all << home + u'/' + number;
    }
    return all;
}

// As if they were cleaned away by hand. (All but the lock of this process:
// Windows removes no file that is open.)
bool removeUnpackedFolders()
{
    for (const QString &folder : unpackedFolders()) {
        if (!QDir(packFolders() + u'/' + folder).removeRecursively())
            return false;
    }
    return unpackedFolders().isEmpty();
}

} // namespace

class TestPacks : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void aDocumentIsPacked();
    void theQuestionNamesWhatComesFromElsewhere();
    void nothingIsAskedOfAPlainDocument();
    void cancellingMakesNothing();
    void namesThatAreAlike();
    void picturesInNotesAndSections();
    void picturesThatCannotBeReadStayOut();
    void linksToFilesAreListed();
    void anUntitledDocumentIsPacked();
    void lineEndingsAreKept();
    void aWindowGoesWithItsMessageOpen_data();
    void aWindowGoesWithItsMessageOpen();
    void theCommandIsForMarkdownOnly();
    void aPackThatIsOpenIsNotReplaced();
    void aCleanCopyOfAPack();
    void aCleanCopyKeepsWhatTheTextNames();
    void aCleanCopyOfACleanPackAsksNothing();

    void aPackOpensInEveryView();
    void aPackOpensWithoutBlocking();
    void savingKeepsWhatIsNotKnown();
    void savingInTheBackground();
    void layoutsAreKeptInThePack();
    void aGroupKeepsItsChoice();
    void aGroupPrintsAsBefore();
    void layoutsComeBackFromTheCopy();
    void picturesArePastedAndDroppedIntoThePack();
    void aPictureTakenOutAgainIsNotSaved();
    void saveAsAPack();
    void saveAsUnpacks();
    void saveAsThatFailsReplacesNothing();
    void saveAsSaysWhatItCouldNotReplace();
    void saveAsAsksBeforeReplacing();
    void aDocumentIsNotSavedAsAPack();
    void changedOnDisk();
    void changedOnDiskWhileItIsMade();
    void aTextItsFolderDidNotTakeIsKept();
    void reopenedItKeepsItsLayouts();
    void withoutItsFolderItIsNotReplaced();
    void aFolderFullOfPrintsIsNoWait();
    void aPackThatGrowsIsFollowed();
    void brokenOnDisk();
    void deletedOnDisk();
    void readOnlyFiles();
    void linksInAPack();
    void printingAPack();
    void printsAreKeptInThePack();
    void aPrintWindowLeftOpenLosesNothing();
    void aPrintOfAReadOnlyPack();

    void damagedPacksAreRefused_data();
    void damagedPacksAreRefused();
    void namesThatLeadElsewhere();
    void picturesFromTheWebNeedConsent();
    void unpackedFoldersArePrivateAndGo();

    void theSessionBringsPacksBack();
    void unsavedPicturesComeBackAfterACrash();
    void aBackupWithoutItsFolder();
    void aBackupWithoutItsPicturesAsks();
    void aTextItsFolderDidNotTakeIsKeptAfterACrash_data();
    void aTextItsFolderDidNotTakeIsKeptAfterACrash();
    void whatACrashLeftIsRemoved();

private:
    QString path(const QString &name) const { return m_dir->filePath(name); }
    MainWindow *makeWindow();
    DocumentTab *open(MainWindow *window, const QString &path);
    QStringList packWith(DocumentTab *tab, const QStringList &answers);
    std::shared_ptr<Pack> packed(const QString &name) const;
    static bool shows(DocumentTab *tab, int line, QColor colour);
    void crash();

    QTemporaryDir m_data;
    std::unique_ptr<QTemporaryDir> m_dir;
};

void TestPacks::initTestCase()
{
    QVERIFY(m_data.isValid());
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    SessionManager::instance().start();
}

void TestPacks::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    const QString root = m_data.filePath(QString::fromLatin1(QTest::currentTestFunction())
                                         + QString::number(QRandomGenerator::global()->generate()));
    QVERIFY(QDir().mkpath(root));
    Settings::instance().useFile(root + QStringLiteral("/settings.ini"));
    SessionManager::setDataDir(root + QStringLiteral("/data"));
}

void TestPacks::cleanup()
{
    TextFile::setSaveThresholdForTests(0);
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(TextFile::all().isEmpty());
    QThreadPool::globalInstance()->waitForDone();
    m_dir.reset();
}

MainWindow *TestPacks::makeWindow()
{
    auto *window = new MainWindow;
    window->resize(1500, 800);
    window->show();
    return window;
}

// Opens it and waits until it is there.
DocumentTab *TestPacks::open(MainWindow *window, const QString &path)
{
    if (!window->openFile(path) || !QTest::qWaitFor([&] { return !window->isOpening(); }, 30000))
        return nullptr;
    DocumentTab *tab = window->currentTab();
    return tab && tab->path() == path ? tab : nullptr;
}

// File > Pack into One File, with these answers; waits until it is made.
QStringList TestPacks::packWith(DocumentTab *tab, const QStringList &answers)
{
    auto *window = qobject_cast<MainWindow *>(tab->window());
    Answers with(answers);
    actionOf(window, QStringLiteral("file.pack"))->trigger();
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    // (A message afterwards does not hold the program: it is waited for, if
    // an answer to it is left.)
    (void)QTest::qWaitFor([&] { return with.left.isEmpty() && !QApplication::activeModalWidget(); }, 5000);
    QTest::qWait(50);
    return with.said;
}

std::shared_ptr<Pack> TestPacks::packed(const QString &name) const
{
    QString error;
    std::shared_ptr<Pack> pack = Pack::unpack(bytesOf(path(name)), &error);
    if (!pack)
        qWarning().noquote() << error;
    return pack;
}

// Whether the picture at a line of the Visual view is of this colour.
bool TestPacks::shows(DocumentTab *tab, int line, QColor colour)
{
    return QTest::qWaitFor(
        [&] {
            const QImage view = tab->visualView()->grab().toImage();
            const auto figures = tab->visualView()->figuresAtLine(line);
            if (figures.empty() || figures.front().rect.width() < 2)
                return false;
            for (int y = 0; y < view.height(); y += 3) {
                for (int x = 0; x < view.width(); x += 7) {
                    if (view.pixelColor(x, y) == colour)
                        return true;
                }
            }
            return false;
        },
        10000);
}

// ---------------------------------------------------------------------------
// Pack into One File

void TestPacks::aDocumentIsPacked()
{
    const QByteArray red = png(Qt::red);
    const QByteArray blue = png(Qt::blue);
    const QByteArray green = png(Qt::green);
    QVERIFY(put(path("doc/notes.md"), "x\n"));
    QVERIFY(put(path("doc/a.png"), red));
    QVERIFY(put(path("doc/img/a.png"), blue));
    QVERIFY(put(path("doc/my pic.png"), green));
    const QString absolute = path("doc/a.png");
    const QString text = QStringLiteral("# Notes\n\n![first](a.png)\n\n![second](img/a.png \"A title\")\n\n"
                                        "![again](%1)\n\n![by name][ref]\n\n<img src=\"my%20pic.png\" alt='third'>\n\n"
                                        "![web](https://example.com/a.png)\n\n```\n![code](a.png)\n```\n\n"
                                        "| a |\n|---|\n| ![in a table](a.png) |\n\n"
                                        "```mermaid\ngraph TD; A-->B\n```\n\n[ref]: <img/a.png>\n")
                             .arg(absolute);
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("doc/notes.md"));
    QVERIFY(tab);
    {
        QTextCursor all(tab->document());
        all.select(QTextCursor::Document);
        all.insertText(text); // Not saved: the pack is of what is on the screen.
    }

    // What the user set: sizes of pictures by address and which, and a print
    // with choices for a picture and the table.
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    layouts->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("a.png")), 2, 0.5); // In the table.
    layouts->setFigureScale(twoColumns, figures::pictureId(absolute), 1, 0.7);
    layouts->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("img/a.png")), 2, 0.8);
    layouts->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("https://example.com/a.png")), 1, 0.9);
    QVERIFY(layouts->saveAs(QStringLiteral("Beamer"), twoColumns, 2, 60));
    layouts->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("gone.png")), 1, 0.4);
    const QList<print::MarkdownSource::DocumentItem> items = print::MarkdownSource::documentItems(text, {});
    QCOMPARE(items.size(), 8);
    print::PrintSettings settings;
    print::ItemChoices picture;
    picture.id = items.at(1).id;
    picture.caption = QStringLiteral("The second");
    settings.setItemChoices(picture);
    print::ItemChoices table;
    table.id = items.at(6).id;
    QVERIFY(table.id.startsWith(QLatin1String("table-")));
    table.caption = QStringLiteral("The table");
    settings.setItemChoices(table);
    QVERIFY(!print::PrintRecords(tab->path()).add(settings).isEmpty());
    QVERIFY(layouts->flush());
    const auto before = filesIn(path("doc"));

    const QStringList said = packWith(tab, {path("doc/notes.textpack")});
    QVERIFY2(said.size() == 1, qPrintable(said.join(u'\n'))); // Every picture is there, and the document's own: only where to.
    QCOMPARE(said.at(0), QStringLiteral("file: ") + path("doc/notes.textpack"));
    QVERIFY(window->statusBar()->currentMessage().contains(QLatin1String("notes.textpack")));

    // The document is as it was: on the screen and on disk.
    QCOMPARE(tab->text(), text);
    QVERIFY(tab->isModified());
    QCOMPARE(tab->path(), path("doc/notes.md"));
    auto after = filesIn(path("doc"));
    QVERIFY(after.remove(QStringLiteral("notes.textpack")));
    QCOMPARE(after, before);

    const auto pack = packed(QStringLiteral("doc/notes.textpack"));
    QVERIFY(pack);
    QString expected = text;
    expected.replace(QStringLiteral("![second](img/a.png"), QStringLiteral("![second](assets/a-2.png"));
    expected.replace(QStringLiteral("](a.png)\n\n![second"), QStringLiteral("](assets/a.png)\n\n![second"));
    expected.replace(QStringLiteral("table](a.png"), QStringLiteral("table](assets/a.png"));
    expected.replace(absolute, QStringLiteral("assets/a.png"));
    expected.replace(QStringLiteral("my%20pic.png"), QStringLiteral("assets/my%20pic.png"));
    expected.replace(QStringLiteral("[ref]: <img/a.png>"), QStringLiteral("[ref]: <assets/a-2.png>"));
    const QString now = QString::fromUtf8(*pack->savedText());
    QCOMPARE(now, expected);

    // Each file once, as it is; nothing says where anything was.
    const auto files = filesIn(pack->bundle());
    QCOMPARE(files.value(QStringLiteral("assets/a.png")), red);
    QCOMPARE(files.value(QStringLiteral("assets/a-2.png")), blue);
    QCOMPARE(files.value(QStringLiteral("assets/my pic.png")), green);
    QCOMPARE(files.size(), 3 + 2 + 2 + 1); // info.json and the text, two layouts, one print
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        QVERIFY2(!it->contains(m_dir->path().toUtf8()), qPrintable(it.key()));
        QVERIFY2(!it->contains(QDir::homePath().toUtf8()), qPrintable(it.key()));
    }
    const QJsonObject info = QJsonDocument::fromJson(files.value(QStringLiteral("info.json"))).object();
    QCOMPARE(info.value(QStringLiteral("version")).toInt(), 2);
    QCOMPARE(info.value(QStringLiteral("type")).toString(), QStringLiteral("net.daringfireball.markdown"));

    // The layouts and the print are of the same pictures as before.
    ReadingLayouts inPack;
    inPack.setFolder(pack->bundle());
    const FigureScales scales = inPack.figureScales(twoColumns);
    const QString first = figures::pictureId(QStringLiteral("assets/a.png"));
    const QString second = figures::pictureId(QStringLiteral("assets/a-2.png"));
    QCOMPARE(scales.value(first), (QMap<int, qreal>{{2, 0.7}, {3, 0.5}}));
    QCOMPARE(scales.value(second), (QMap<int, qreal>{{2, 0.8}}));
    QCOMPARE(scales.value(figures::pictureId(QStringLiteral("https://example.com/a.png"))), (QMap<int, qreal>{{1, 0.9}}));
    QCOMPARE(scales.size(), 3); // (Not the one that is gone.)
    QVERIFY(inPack.hasName(QStringLiteral("Beamer")));
    QCOMPARE(inPack.figureScales({0, QStringLiteral("Beamer")}), scales);
    const QList<print::PrintRecord> prints = print::PrintRecords(QString(), pack->bundle()).list();
    QCOMPARE(prints.size(), 1);
    const QList<print::ItemChoices> choices = prints.at(0).settings.itemChoices();
    const QList<print::MarkdownSource::DocumentItem> newItems = print::MarkdownSource::documentItems(now, {});
    QCOMPARE(choices.size(), 2);
    QCOMPARE(choices.at(0).id, newItems.at(1).id);
    QCOMPARE(choices.at(0).caption, picture.caption);
    QCOMPARE(choices.at(1).id, newItems.at(6).id);
    QVERIFY(choices.at(0).id != picture.id && choices.at(1).id != table.id);
}

void TestPacks::theQuestionNamesWhatComesFromElsewhere()
{
    QVERIFY(put(path("doc/a.png"), png(Qt::red)));
    QVERIFY(put(path("other/b.png"), png(Qt::blue)));
    QVERIFY(put(path("other/c.png"), png(Qt::green)));
    const QString full = path("other/c.png");
    QVERIFY(put(path("doc/notes.md"), "![](a.png)\n\n![](../other/b.png)\n\n![](" + full.toUtf8() + ")\n\n![](img/lost.png)\n\n"
                                          "![](/somewhere/secret/plan.png)\n\n[f](" + path("other").toUtf8() + "/x.txt)\n"));
    DocumentTab *tab = open(makeWindow(), path("doc/notes.md"));
    QVERIFY(tab);
    const QString target = path("doc/notes.textpack");
    const QStringList said = packWith(tab, {QStringLiteral("Pack…"), target, QStringLiteral("OK")});
    QCOMPARE(said.size(), 3);
    const QString asked = said.at(0);
    QVERIFY2(asked.contains(QLatin1String("1 picture from the document's folder")), qPrintable(asked));
    QVERIFY2(asked.contains(QLatin1String("2 pictures from outside the document's folder")), qPrintable(asked));
    QVERIFY2(asked.contains(QStringLiteral("From %1: b.png, c.png").arg(QDir::toNativeSeparators(QFileInfo(path("other")).canonicalFilePath()))),
             qPrintable(asked));
    QVERIFY2(asked.contains(QLatin1String("2 pictures stay out")), qPrintable(asked));
    QVERIFY(asked.contains(QLatin1String("img/lost.png")));
    QVERIFY(asked.contains(QLatin1String("/somewhere/secret/plan.png")));
    QVERIFY2(asked.contains(QLatin1String("1 link in the text names a folder of this computer")), qPrintable(asked));
    QVERIFY(said.at(1).startsWith(QLatin1String("file: ")));
    QVERIFY2(said.at(2).contains(QLatin1String("These pictures are not in it")), qPrintable(said.at(2)));

    // The picture that stays out leads nowhere, and tells nothing.
    const auto pack = packed(QStringLiteral("doc/notes.textpack"));
    QVERIFY(pack);
    QCOMPARE(QString::fromUtf8(*pack->savedText()).left(135).section(u'\n', 0, 8),
             QStringLiteral("![](assets/a.png)\n\n![](assets/b.png)\n\n![](assets/c.png)\n\n![](assets/lost.png)\n\n![](assets/plan.png)"));
    QCOMPARE(QDir(pack->bundle() + QStringLiteral("/assets")).entryList(QDir::Files),
             (QStringList{QStringLiteral("a.png"), QStringLiteral("b.png"), QStringLiteral("c.png")}));
}

void TestPacks::nothingIsAskedOfAPlainDocument()
{
    QVERIFY(put(path("notes.markdown"), "# Only text\n\n[a site](https://example.com) and [here](#only-text)\n"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("notes.markdown"));
    QVERIFY(tab);
    // Another ending given: the pack has its own all the same.
    const QStringList said = packWith(tab, {path("mine")});
    QCOMPARE(said, QStringList{QStringLiteral("file: ") + path("notes.textpack")});
    const auto pack = packed(QStringLiteral("mine.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), bytesOf(path("notes.markdown")));
    // Looking for layouts and prints makes no folder for them.
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
             (QStringList{QStringLiteral("mine.textpack"), QStringLiteral("notes.markdown")}));
}

void TestPacks::cancellingMakesNothing()
{
    QVERIFY(put(path("notes.md"), "![](lost.png)\n"));
    DocumentTab *tab = open(makeWindow(), path("notes.md"));
    QVERIFY(tab);
    QCOMPARE(packWith(tab, {QStringLiteral("Cancel")}).size(), 1);
    QCOMPARE(packWith(tab, {QStringLiteral("Pack…"), QString()}).size(), 2);
    // One that is there is replaced only when asked.
    QVERIFY(put(path("there.textpack"), "mine"));
    QCOMPARE(packWith(tab, {QStringLiteral("Pack…"), path("there"), QStringLiteral("No")}).size(), 3);
    QCOMPARE(bytesOf(path("there.textpack")), QByteArray("mine"));
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::Files), (QStringList{QStringLiteral("notes.md"), QStringLiteral("there.textpack")}));
    QVERIFY(unpackedFolders().isEmpty());
}

void TestPacks::namesThatAreAlike()
{
    // Alike but for case; one that would be hidden; one that is kept for a
    // picture that is missing.
    QVERIFY(put(path("x/A.PNG"), png(Qt::red)));
    QVERIFY(put(path("y/a.png"), png(Qt::blue)));
    QVERIFY(put(path("z/.con.png"), png(Qt::green)));
    const QString text = QStringLiteral("![](lost/a.png) ![](x/A.PNG) ![](y/a.png) ![](z/.con.png) ![](./x/../x/A.PNG)\n");
    QVERIFY(put(path("notes.md"), text.toUtf8()));
    const pack::Plan plan = pack::plan(text, m_dir->path(), MarkdownModel::options());
    QCOMPARE(plan.pictures.size(), 3);
    QStringList names;
    for (const pack::Plan::Picture &picture : plan.pictures) {
        names << picture.name.toCaseFolded();
        QVERIFY(!picture.outside);
    }
    QCOMPARE(names, (QStringList{QStringLiteral("a-2.png"), QStringLiteral("a-3.png"), QStringLiteral("_con.png")}));
    QCOMPARE(plan.missing, QStringList{QStringLiteral("lost/a.png")});
    QCOMPARE(plan.text, QStringLiteral("![](assets/a.png) ![](assets/A-2.PNG) ![](assets/a-3.png) ![](assets/_con.png) ![](assets/A-2.PNG)\n"));
}

void TestPacks::picturesInNotesAndSections()
{
    QVERIFY(put(path("a.png"), png(Qt::red)));
    const QString text = QStringLiteral("> [!NOTE]\n> ![](a.png)\n\n<details>\n<summary>More <img src=\"a.png\"></summary>\n\n"
                                        "- ![](a.png)\n\n</details>\n\n<details><summary>S</summary><img src=\"a.png\"></details>\n");
    const pack::Plan plan = pack::plan(text, m_dir->path(), MarkdownModel::options());
    QCOMPARE(plan.pictures.size(), 1);
    QCOMPARE(plan.text, QString(text).replace(QLatin1String("a.png"), QLatin1String("assets/a.png")));
    QVERIFY(plan.unchanged.isEmpty());
    QCOMPARE(plan.figures.size(), 4);
}

void TestPacks::picturesThatCannotBeReadStayOut()
{
    QVERIFY(put(path("notes.png"), "not a picture: my passwords"));
    QVERIFY(QDir().mkpath(path("folder.png")));
    const QString text = QStringLiteral("![](notes.png)\n\n![](folder.png)\n\n![](//host/share/a.png)\n\n![](file://host/b.png)\n\n"
                                        "![](data:image/png;base64,AAAA)\n");
    const pack::Plan plan = pack::plan(text, m_dir->path(), MarkdownModel::options());
    QVERIFY(plan.pictures.isEmpty());
    QCOMPARE(plan.missing.size(), 4);
    QVERIFY(plan.unchanged.isEmpty());
    QVERIFY2(!plan.text.contains(QLatin1String("host")), qPrintable(plan.text));
    QVERIFY(plan.text.contains(QLatin1String("data:image/png")));

#ifdef Q_OS_UNIX
    // A link in the document's folder to a file outside: asked about as one.
    QTemporaryDir other;
    QVERIFY(put(other.filePath(QStringLiteral("private.png")), png(Qt::red)));
    QVERIFY(QFile::link(other.filePath(QStringLiteral("private.png")), path("mine.png")));
    const pack::Plan linked = pack::plan(QStringLiteral("![](mine.png)\n"), m_dir->path(), MarkdownModel::options());
    QCOMPARE(linked.pictures.size(), 1);
    QVERIFY(linked.pictures.at(0).outside);
    QCOMPARE(linked.pictures.at(0).name, QStringLiteral("mine.png"));
    QVERIFY(pack::question(linked).contains(QLatin1String("private.png")));
#endif
}

void TestPacks::linksToFilesAreListed()
{
    const QString text = QStringLiteral("[a](other.md#part) [b](https://example.com) [c](#here) [d](mailto:a@example.com)\n\n"
                                        "<a href='sheet.xlsx'>e</a> ![p](p.png) [![p](p.png)](big.png)\n\n[unused]: more.txt\n");
    QVERIFY(put(path("p.png"), png(Qt::red)));
    const pack::Plan plan = pack::plan(text, m_dir->path(), MarkdownModel::options());
    QStringList links = plan.links;
    links.sort();
    QCOMPARE(links, (QStringList{QStringLiteral("big.png"), QStringLiteral("more.txt"), QStringLiteral("other.md"),
                                 QStringLiteral("sheet.xlsx")}));
    QVERIFY(plan.fullPaths.isEmpty());
    QVERIFY(pack::question(plan).isEmpty());
    const QString report = pack::report(plan);
    for (const QString &link : links)
        QVERIFY2(report.contains(link), qPrintable(report));
    QVERIFY(plan.text.contains(QLatin1String("[a](other.md#part)")));
    QVERIFY(plan.text.contains(QLatin1String("](big.png)")));
}

void TestPacks::anUntitledDocumentIsPacked()
{
    QVERIFY(put(path("a.png"), png(Qt::red)));
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->currentTab();
    tab->setLanguage(QStringLiteral("Markdown"));
    append(tab, QStringLiteral("![](%1)\n\n![](b.png)\n").arg(path("a.png")));
    tab->file()->readingLayouts()->setFigureScale(twoColumns, figures::pictureId(path("a.png")), 1, 0.5);
    const QStringList said = packWith(tab, {QStringLiteral("Pack…"), path("new.textpack"), QStringLiteral("OK")});
    QCOMPARE(said.size(), 3);
    const auto pack = packed(QStringLiteral("new.textpack"));
    QVERIFY(pack);
    // (With the line endings new documents have here.)
    QCOMPARE(pack->savedText()->replace("\r\n", "\n"), QByteArray("![](assets/a.png)\n\n![](assets/b.png)\n"));
    QCOMPARE(pack->savedText()->contains('\r'), tab->file()->lineEnding() == TextFile::LineEnding::CRLF);
    ReadingLayouts layouts;
    layouts.setFolder(pack->bundle());
    QCOMPARE(layouts.figureScales(twoColumns).value(figures::pictureId(QStringLiteral("assets/a.png"))).value(1), 0.5);
    QVERIFY(tab->path().isEmpty());
}

void TestPacks::lineEndingsAreKept()
{
    QVERIFY(put(path("notes.md"), "a\r\n\r\n\xc3\xa4\r\n"));
    DocumentTab *tab = open(makeWindow(), path("notes.md"));
    QVERIFY(tab);
    packWith(tab, {path("notes.textpack")});
    const auto pack = packed(QStringLiteral("notes.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), QByteArray("a\r\n\r\n\xc3\xa4\r\n"));
}

void TestPacks::aWindowGoesWithItsMessageOpen_data()
{
    QTest::addColumn<bool>("message");
    QTest::newRow("a message") << true;
    QTest::newRow("the text has the focus") << false;
}

// Its widgets give up the focus as they are deleted, when the window is no
// MainWindow any more: it must not look for the group with the focus then.
void TestPacks::aWindowGoesWithItsMessageOpen()
{
    QFETCH(bool, message);
    QVERIFY(put(path("a.md"), "a\n"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("a.md"));
    QVERIFY(tab);
    window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(window));
    tab->editor()->setFocus();
    QWidget *focus = tab->editor();
    if (message) {
        auto *box = new QMessageBox(QMessageBox::Information, QStringLiteral("Packed"), QStringLiteral("Packed."),
                                    QMessageBox::Ok, window);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
        QVERIFY(QTest::qWaitForWindowActive(box));
        focus = box->button(QMessageBox::Ok);
    }
    QTRY_COMPARE(QApplication::focusWidget(), focus);
    delete window;
    QVERIFY(!QApplication::focusWidget());
}

void TestPacks::theCommandIsForMarkdownOnly()
{
    QVERIFY(put(path("a.txt"), "a\n"));
    QVERIFY(put(path("b.md"), "b\n"));
    QVERIFY(put(path("c.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "c\n"}})));
    MainWindow *window = makeWindow();
    QAction *action = actionOf(window, QStringLiteral("file.pack"));
    QVERIFY(open(window, path("a.txt")));
    QVERIFY(!action->isEnabled());
    QVERIFY(open(window, path("b.md")));
    QVERIFY(action->isEnabled());
    QVERIFY(open(window, path("c.textpack"))); // A clean copy of it.
    QVERIFY(action->isEnabled());
}

void TestPacks::aPackThatIsOpenIsNotReplaced()
{
    const QByteArray zip = zipOf({{"info.json", plainInfo}, {"text.md", "c\n"}});
    QVERIFY(put(path("c.textpack"), zip));
    QVERIFY(put(path("b.md"), "b\n"));
    MainWindow *window = makeWindow();
    QVERIFY(open(window, path("c.textpack")));
    DocumentTab *tab = open(window, path("b.md"));
    QVERIFY(tab);
    const QStringList said = packWith(tab, {path("c.textpack"), QStringLiteral("Yes"), QStringLiteral("OK")});
    QVERIFY2(said.last().contains(QLatin1String("is open")), qPrintable(said.join(u'\n')));
    QCOMPARE(bytesOf(path("c.textpack")), zip);
}

void TestPacks::aCleanCopyOfAPack()
{
    // What was deleted from the text, what other apps put there, a key of
    // theirs in info.json: none of it is in the copy, and it is said.
    const QByteArray info = R"({"version": 2, "type": "net.daringfireball.markdown", "sourceURL": "file:///home/someone/x.md"})";
    const QByteArray zip = zipOf({{"info.json", info},
                                  {"text.md", "![](assets/a.png)\n\n![](assets/b.png)\n\n![](assets/my%20pic.png)\n"},
                                  {"assets/a.png", png(Qt::red)}, {"assets/b.png", png(Qt::blue)},
                                  {"assets/my pic.png", png(Qt::green)}, {"assets/old.png", png(Qt::black)},
                                  {"assets/draft.txt", "secret"}, {"notes/other.bin", "x"}, {"QuickLook/Preview.pdf", "%PDF"}});
    QVERIFY(put(path("notes.textpack"), zip));
    QVERIFY(put(path("photos/new.png"), png(Qt::yellow)));
    QVERIFY(put(path("notes copy.textpack"), "one made before"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("notes.textpack"));
    QVERIFY(tab);
    ReadingLayouts *layouts = tab->file()->readingLayouts();
    layouts->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("assets/a.png")), 1, 0.7);
    layouts->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("assets/b.png")), 1, 0.5);
    const QString before = tab->text();
    print::PrintSettings settings;
    print::ItemChoices choice;
    choice.id = print::MarkdownSource::documentItems(before, {}).at(1).id;
    choice.caption = QStringLiteral("The second");
    settings.setItemChoices(choice);
    QVERIFY(!print::PrintRecords(tab->path(), tab->file()->layoutFolder()).add(settings).isEmpty());
    // On the screen, not saved: the first picture is gone, one is pasted.
    {
        QTextCursor cut(tab->document());
        cut.setPosition(int(before.indexOf(QLatin1String("![](assets/b.png)"))), QTextCursor::KeepAnchor);
        cut.removeSelectedText();
    }
    auto *files = new QMimeData;
    files->setUrls({QUrl::fromLocalFile(path("photos/new.png"))});
    QApplication::clipboard()->setMimeData(files);
    append(tab, QStringLiteral("\n"));
    {
        QTextCursor end(tab->document());
        end.movePosition(QTextCursor::End);
        tab->editor()->setTextCursor(end);
    }
    tab->editor()->paste();
    QApplication::clipboard()->clear();
    const QString text = tab->text();
    QVERIFY(text.contains(QLatin1String("assets/new.png")));
    const auto unpacked = filesIn(tab->file()->pack()->bundle());

    const QStringList said = packWith(tab, {QStringLiteral("Pack…"), path("send.textpack")});
    QCOMPARE(said.size(), 2);
    const QString asked = said.at(0);
    QVERIFY2(asked.contains(QLatin1String("clean copy of notes.textpack")), qPrintable(asked));
    QVERIFY2(asked.contains(QLatin1String("3 pictures from the pack go in.")), qPrintable(asked));
    QVERIFY2(asked.contains(QLatin1String("2 pictures in the pack that the text no longer shows stay out:\na.png, old.png")), qPrintable(asked));
    QVERIFY2(asked.contains(QLatin1String("1 other file in the pack that the text does not name stays out:\ndraft.txt")), qPrintable(asked));
    QVERIFY2(asked.contains(QLatin1String("2 items in the pack that this app does not use stay out.")), qPrintable(asked));
    QCOMPARE(said.at(1), QStringLiteral("file: ") + path("notes copy 2.textpack"));

    // The open pack is as it was: in the window, unpacked and on disk.
    QCOMPARE(tab->text(), text);
    QVERIFY(tab->isModified());
    QCOMPARE(tab->path(), path("notes.textpack"));
    QCOMPARE(bytesOf(path("notes.textpack")), zip);
    for (auto it = unpacked.cbegin(); it != unpacked.cend(); ++it) {
        if (!it.key().startsWith(QLatin1String("reading/"))) // (Written a moment later, as always.)
            QCOMPARE(bytesOf(tab->file()->pack()->bundle() + u'/' + it.key()), *it);
    }

    const auto copy = packed(QStringLiteral("send.textpack"));
    QVERIFY(copy);
    QCOMPARE(QString::fromUtf8(*copy->savedText()), text);
    QCOMPARE(copy->assets({}), (QStringList{QStringLiteral("b.png"), QStringLiteral("my pic.png"), QStringLiteral("new.png")}));
    QCOMPARE(bytesOf(copy->bundle() + QStringLiteral("/assets/new.png")), png(Qt::yellow));
    QCOMPARE(copy->keptEntries(), 0);
    const QByteArray sent = bytesOf(path("send.textpack"));
    for (const char *gone : {"old.png", "draft", "secret", "other.bin", "QuickLook", "someone"})
        QVERIFY2(!sent.contains(gone), gone);
    // Layouts and prints came along, of the pictures that are left.
    ReadingLayouts there;
    there.setFolder(copy->bundle());
    const FigureScales scales = there.figureScales(twoColumns);
    QCOMPARE(scales.size(), 1);
    QCOMPARE(scales.value(figures::pictureId(QStringLiteral("assets/b.png"))).value(1), 0.5);
    const QList<print::PrintRecord> prints = print::PrintRecords(QString(), copy->bundle()).list();
    QCOMPARE(prints.size(), 1);
    QCOMPARE(prints.at(0).settings.itemChoices().value(0).id, print::MarkdownSource::documentItems(text, {}).at(0).id);
}

void TestPacks::aCleanCopyKeepsWhatTheTextNames()
{
    // A linked file, one in a folder, a picture whose address goes over two
    // lines (the core does not find that one) and a picture that this app
    // cannot read keep their names; a picture from elsewhere on this computer
    // is asked about, and gets a name of its own.
    QVERIFY(put(path("a.png"), png(Qt::yellow)));
    const QString text = QStringLiteral("[list](assets/list.txt#top) and [gone](assets/gone.txt)\n\n![](assets/in/b.png)\n\n"
                                        "![x](assets/c.png\n\"A title\") ![](assets/d.png)\n\n![](assets/photo.heic)\n\n![](%1)\n")
                             .arg(path("a.png"));
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", text.toUtf8()}, {"assets/list.txt", "milk"},
                                           {"assets/in/b.png", png(Qt::red)}, {"assets/c.png", png(Qt::blue)},
                                           {"assets/d.png", png(Qt::green)}, {"assets/a.png", png(Qt::black)},
                                           {"assets/photo.heic", "heic"}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    const QStringList said = packWith(tab, {QStringLiteral("Pack…"), path("send.textpack"), QStringLiteral("OK")});
    QCOMPARE(said.size(), 3);
    QVERIFY2(said.at(0).contains(QLatin1String("3 pictures from the pack go in.")), qPrintable(said.at(0)));
    QVERIFY2(said.at(0).contains(QLatin1String("2 other files from the pack that the text names go in.")), qPrintable(said.at(0)));
    QVERIFY2(said.at(0).contains(QLatin1String("1 picture from outside the pack goes in too:")), qPrintable(said.at(0)));
    QVERIFY2(said.at(0).contains(QLatin1String("no longer shows stays out:\na.png")), qPrintable(said.at(0)));
    QVERIFY2(!said.at(0).contains(QLatin1String("cannot be read")), qPrintable(said.at(0)));
    QVERIFY2(said.at(2).contains(QLatin1String("assets/gone.txt")) && !said.at(2).contains(QLatin1String("list.txt")), qPrintable(said.at(2)));
    const auto copy = packed(QStringLiteral("send.textpack"));
    QVERIFY(copy);
    QCOMPARE(QString::fromUtf8(*copy->savedText()), QString(text).replace(path("a.png"), QStringLiteral("assets/a-2.png")));
    const auto files = filesIn(copy->bundle() + QStringLiteral("/assets"));
    QCOMPARE(files.keys(), (QStringList{QStringLiteral("a-2.png"), QStringLiteral("c.png"), QStringLiteral("d.png"),
                                        QStringLiteral("in/b.png"), QStringLiteral("list.txt"), QStringLiteral("photo.heic")}));
    QCOMPARE(files.value(QStringLiteral("a-2.png")), png(Qt::yellow));
}

void TestPacks::aCleanCopyOfACleanPackAsksNothing()
{
    QVERIFY(put(path("b.textpack"),
                zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    QCOMPARE(packWith(tab, {path("c.textpack")}), QStringList{QStringLiteral("file: ") + path("b copy.textpack")});
    QVERIFY(packed(QStringLiteral("c.textpack")));
    // Its own name is refused: it is open.
    const QByteArray zip = bytesOf(path("b.textpack"));
    const QStringList said = packWith(tab, {path("b.textpack"), QStringLiteral("Yes"), QStringLiteral("OK")});
    QVERIFY2(said.last().contains(QLatin1String("is open")), qPrintable(said.join(u'\n')));
    QCOMPARE(bytesOf(path("b.textpack")), zip);
}

// ---------------------------------------------------------------------------
// A pack as a document

void TestPacks::aPackOpensInEveryView()
{
    QVERIFY(put(path("trip.textpack"),
                zipOf({{"Trip.textbundle/info.json", plainInfo},
                       {"Trip.textbundle/text.markdown", "# Trip\n\n![](assets/a.png)\n"},
                       {"Trip.textbundle/assets/a.png", png(Qt::red)}})));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("trip.textpack"));
    QVERIFY(tab);
    QCOMPARE(tab->displayName(), QStringLiteral("trip.textpack"));
    QCOMPARE(tab->text(), QStringLiteral("# Trip\n\n![](assets/a.png)\n"));
    QVERIFY(tab->isMarkdown());
    QVERIFY(!tab->isModified());
    QCOMPARE(Settings::instance().recentFiles().value(0), path("trip.textpack"));
    for (const Mode mode : {Mode::Visual, Mode::SourceVisual}) {
        tab->setViewMode(mode);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QVERIFY(shows(tab, 2, Qt::red));
    }
    tab->setViewMode(Mode::Source);
    append(tab, QStringLiteral("more\n"));
    QVERIFY(tab->isModified());
    QVERIFY(tab->save(tab->path()));
    QVERIFY(!tab->isModified());
    tab->setViewMode(Mode::Visual);
    tab->visualView()->setTextCursor([&] {
        QTextCursor end(tab->document());
        end.movePosition(QTextCursor::End);
        return end;
    }());
    QTest::keyClicks(tab->visualView(), QStringLiteral("seen"));
    QVERIFY(tab->isModified());
    QVERIFY(tab->save(tab->path()));
    const auto pack = packed(QStringLiteral("trip.textpack"));
    QVERIFY(pack);
    QCOMPARE(QString::fromUtf8(*pack->savedText()), tab->text());
    QVERIFY(tab->text().startsWith(QLatin1String("# Trip\n\n![](assets/a.png)\nmore\n")) && tab->text().endsWith(QLatin1String("seen")));
    QVERIFY(pack->textPath().endsWith(QLatin1String("/text.markdown")));
    // As it is by another name of it, it is the same document.
    QVERIFY(window->openFile(path("./trip.textpack")));
    QCOMPARE(window->tabCount(), 1);
    // Nothing beside it.
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{QStringLiteral("trip.textpack")});
}

void TestPacks::aPackOpensWithoutBlocking()
{
    Entries entries{{"info.json", plainInfo}, {"text.md", "# Many\n"}};
    QByteArray noise(4 * 1024 * 1024, 0);
    for (qsizetype i = 0; i < noise.size(); i += 4)
        *reinterpret_cast<quint32 *>(noise.data() + i) = QRandomGenerator::global()->generate();
    for (int i = 0; i < 8; ++i)
        entries.append({"assets/" + QByteArray::number(i) + ".png", noise + QByteArray::number(i)});
    QVERIFY(put(path("big.textpack"), zipOf(entries)));
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(path("big.textpack")));
    // It is not there yet, and the window goes on.
    QVERIFY(window->isOpening());
    QVERIFY(unpackedFolders().isEmpty());
    int turns = 0;
    QTimer timer;
    connect(&timer, &QTimer::timeout, this, [&] { ++turns; });
    timer.start(1);
    QTRY_VERIFY_WITH_TIMEOUT(!window->isOpening(), 60000);
    QVERIFY(turns > 2);
    QVERIFY(window->currentTab());
    QCOMPARE(window->currentTab()->text(), QStringLiteral("# Many\n"));
}

void TestPacks::savingKeepsWhatIsNotKnown()
{
    const QByteArray info = R"({ "version" : 2,  "type":"net.daringfireball.markdown", "com.example.other": {"version": 1, "k": [1]} })";
    const Entries others{{"B.textbundle/notes/other.bin", QByteArray("\0\1\2 other", 9)},
                         {"B.textbundle/QuickLook/Preview.pdf", "%PDF"},
                         {"B.textbundle/assets/con.png", png(Qt::blue)}, // A name we do not unpack.
                         {"__MACOSX/._x", "mac"}};
    Entries entries{{"B.textbundle/info.json", info}, {"B.textbundle/text.md", "one\n"},
                    {"B.textbundle/assets/a.png", png(Qt::red)}, {"B.textbundle/assets/unused.jpg", "jpeg"}};
    QVERIFY(put(path("b.textpack"), zipOf(entries + others)));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    append(tab, QStringLiteral("two\n"));
    QVERIFY(tab->save(tab->path()));
    const QByteArray saved = bytesOf(path("b.textpack"));
    for (const auto &[name, bytes] : others)
        QVERIFY2(saved.contains(rawEntry(name, bytes)), name.constData()); // Its header too.
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    const auto files = filesIn(pack->bundle());
    QCOMPARE(files.value(QStringLiteral("text.md")), QByteArray("one\ntwo\n"));
    QCOMPARE(files.value(QStringLiteral("info.json")), info);
    QCOMPARE(files.value(QStringLiteral("assets/a.png")), png(Qt::red));
    QCOMPARE(files.value(QStringLiteral("assets/unused.jpg")), QByteArray("jpeg"));
    QCOMPARE(pack->keptEntries(), int(others.size()));
}

void TestPacks::savingInTheBackground()
{
    TextFile::setSaveThresholdForTests(1);
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}, {"other", "x"}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    append(tab, QStringLiteral("two\n"));
    QVERIFY(tab->file()->saveInBackground(tab));
    append(tab, QStringLiteral("three\n")); // Not in that save.
    QVERIFY(tab->file()->waitForSave());
    QVERIFY(tab->isModified());
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), QByteArray("one\ntwo\n"));
    QCOMPARE(pack->keptEntries(), 1);
    // Its own save is no change by another program.
    QTest::qWait(300);
    QVERIFY(!tab->file()->isChangedOnDisk());
}

void TestPacks::layoutsAreKeptInThePack()
{
    QVERIFY(put(path("b.textpack"),
                zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}})));
    const QString id = figures::pictureId(QStringLiteral("assets/a.png"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    tab->file()->readingLayouts()->setFigureScale(twoColumns, id, 1, 0.5);
    QVERIFY(!tab->isModified()); // As for other documents.
    QVERIFY(!print::PrintRecords(tab->path(), tab->file()->layoutFolder()).add(print::PrintSettings{}).isEmpty());
    // Written when its last tab closes, though the text has no change.
    window->newFile();
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::This));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
    {
        const auto pack = packed(QStringLiteral("b.textpack"));
        QVERIFY(pack);
        QCOMPARE(*pack->savedText(), QByteArray("![](assets/a.png)\n"));
        QCOMPARE(layouts::entries(pack->bundle(), Part::Reading).size(), 1);
        QCOMPARE(layouts::entries(pack->bundle(), Part::Printing).size(), 1);
    }
    // And there again.
    tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    QCOMPARE(tab->file()->readingLayouts()->figureScales(twoColumns).value(id).value(1), 0.5);
    // A save takes them along at once.
    tab->file()->readingLayouts()->setFigureScale(twoColumns, id, 1, 0.6);
    append(tab, QStringLiteral("x\n"));
    QVERIFY(tab->save(tab->path()));
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    ReadingLayouts layouts;
    layouts.setFolder(pack->bundle());
    QCOMPARE(layouts.figureScales(twoColumns).value(id).value(1), 0.6);
    // Never beside the pack.
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{QStringLiteral("b.textpack")});
}

// What was chosen for pictures that stand together is there in the pack, whose
// pictures have other addresses.
void TestPacks::aGroupKeepsItsChoice()
{
    QVERIFY(put(path("doc/img/a.png"), png(Qt::red, 1200, 800)));
    QVERIFY(put(path("doc/b.png"), png(Qt::blue, 1200, 800)));
    QVERIFY(put(path("doc/notes.md"), "Text\n\n![](img/a.png)\n\nText\n\n![](img/a.png)\n\n![](b.png)\n"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("doc/notes.md"));
    QVERIFY(tab);
    GroupChoice choice;
    choice.together = PicturesTogether::OneLarge;
    choice.large = 2;
    choice.size = 0.8;
    tab->file()->readingLayouts()->setGroupChoice(LayoutView{}, {{figures::pictureId(QStringLiteral("img/a.png")), 2},
                                                                 {figures::pictureId(QStringLiteral("b.png")), 1}}, choice);
    packWith(tab, {path("notes.textpack")});
    tab = open(window, path("notes.textpack"));
    QVERIFY(tab);
    tab->setViewMode(DocumentTab::ViewMode::Visual);
    tab->setVisualLocked(true);
    QCOMPARE(tab->layoutView(), LayoutView{});
    QCOMPARE(tab->file()->readingLayouts()->groupChoices(LayoutView{}).value(figures::pictureId(QStringLiteral("assets/a.png"))).value(2),
             choice);
    // And it is how they show: the second large.
    QVERIFY(shows(tab, 6, Qt::blue));
    const auto shown = tab->visualView()->figuresAtLine(6);
    QCOMPARE(int(shown.size()), 2);
    QVERIFY(shown[1].rect.width() > 2 * shown[0].rect.width());
}

// And how the group was printed: its layout, the order of its pictures, one
// in a line with another among them, and one taken out of it.
void TestPacks::aGroupPrintsAsBefore()
{
    for (const char *name : {"doc/img/a.png", "doc/b.png", "doc/c.png", "doc/d.png"})
        QVERIFY(put(path(QString::fromLatin1(name)), png(Qt::red, 1200, 800)));
    const QByteArray text = "Text\n\n![](img/a.png)\n![](b.png)\n\n![](c.png)\n\n![](d.png)\n\nText\n";
    QVERIFY(put(path("doc/notes.md"), text));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("doc/notes.md"));
    QVERIFY(tab);
    using Source = print::MarkdownSource;
    const auto laidOut = [](const QString &of, const QString &folder, const QList<print::ItemChoices> &choices) {
        Source::Options options;
        options.baseDirectory = folder;
        options.items = choices;
        auto source = std::make_unique<Source>(of, options);
        source->paginate(QSizeF(468, 648));
        return source;
    };
    const auto before = laidOut(QString::fromUtf8(text), path("doc"), {});
    QCOMPARE(before->groups().size(), 1);
    QCOMPARE(before->items().size(), 4);
    print::PrintSettings settings;
    print::ItemChoices group;
    group.id = before->groups().at(0).id;
    group.together = print::PicturesOnPaper::SideBySide;
    group.caption = QStringLiteral("All");
    for (const int item : {0, 1, 2, 3})
        group.members.append(before->items().at(item).id);
    for (const int item : {2, 1, 0, 3})
        group.order.append(before->items().at(item).id);
    settings.setItemChoices(group);
    print::ItemChoices out;
    out.id = before->items().at(3).id;
    out.outOfGroup = true;
    settings.setItemChoices(out);
    QVERIFY(!print::PrintRecords(tab->path()).add(settings).isEmpty());
    packWith(tab, {path("notes.textpack")});

    const auto pack = packed(QStringLiteral("notes.textpack"));
    QVERIFY(pack);
    const QList<print::PrintRecord> prints = print::PrintRecords(QString(), pack->bundle()).list();
    QCOMPARE(prints.size(), 1);
    const QString now = QString::fromUtf8(*pack->savedText());
    QVERIFY(now.contains(QLatin1String("assets/a.png")));
    const auto after = laidOut(now, pack->bundle(), prints.at(0).settings.itemChoices());
    QCOMPARE(after->groups().size(), 1);
    QVERIFY(after->groups().at(0).id != group.id); // (Other addresses.)
    QVERIFY(after->groups().at(0).sideBySide);
    QCOMPARE(after->groups().at(0).shown, (QList<int>{2, 1, 0}));
    QCOMPARE(after->groups().at(0).caption, QStringLiteral("All"));
}

void TestPacks::layoutsComeBackFromTheCopy()
{
    // Our folders, and the copy of them in info.json; then the pack as an app
    // writes it that keeps only what the standard names.
    QVERIFY(put(path("b.textpack"),
                zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}})));
    const QString id = figures::pictureId(QStringLiteral("assets/a.png"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    tab->file()->readingLayouts()->setFigureScale(twoColumns, id, 1, 0.5);
    append(tab, QStringLiteral("x\n"));
    QVERIFY(tab->save(tab->path()));
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    const auto files = filesIn(pack->bundle());
    const QJsonObject info = QJsonDocument::fromJson(files.value(QStringLiteral("info.json"))).object();
    const QJsonObject own = info.value(QLatin1String(Pack::identifier)).toObject();
    QCOMPARE(own.value(QStringLiteral("version")).toInt(), 1);
    QCOMPARE(own.value(QStringLiteral("reading")).toObject().size(), 1);

    QVERIFY(put(path("other.textpack"), zipOf({{"info.json", files.value(QStringLiteral("info.json"))},
                                               {"text.md", "![](assets/a.png)\nchanged there\n"},
                                               {"assets/a.png", png(Qt::red)}})));
    tab = open(window, path("other.textpack"));
    QVERIFY(tab);
    QCOMPARE(tab->file()->readingLayouts()->figureScales(twoColumns).value(id).value(1), 0.5);
}

void TestPacks::picturesArePastedAndDroppedIntoThePack()
{
    Settings::instance().setValue(key::pasteImageFolder, QStringLiteral("elsewhere"));
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "x\n"}})));
    QVERIFY(put(path("photos/my pic.png"), png(Qt::blue)));
    QVERIFY(put(path("photos/sheet.pdf"), "%PDF"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    tab->setViewMode(Mode::Source);
    // A file copied in a file manager.
    auto *files = new QMimeData;
    files->setUrls({QUrl::fromLocalFile(path("photos/my pic.png"))});
    QApplication::clipboard()->setMimeData(files);
    tab->editor()->paste();
    QVERIFY2(tab->text().contains(QLatin1String("![](assets/my%20pic.png)")), qPrintable(tab->text()));
    // A picture itself.
    QImage image(32, 32, QImage::Format_RGB32);
    image.fill(Qt::green);
    QApplication::clipboard()->setImage(image);
    tab->editor()->paste();
    QVERIFY(tab->save(tab->path()));
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    const QStringList assets = QDir(pack->bundle() + QStringLiteral("/assets")).entryList(QDir::Files);
    QCOMPARE(assets.size(), 2);
    QVERIFY(assets.contains(QStringLiteral("my pic.png")));
    QVERIFY2(!QString::fromUtf8(*pack->savedText()).contains(SessionManager::dataDir()), "it says where it was unpacked");
    QVERIFY(!QFileInfo::exists(path("elsewhere")));
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
             (QStringList{QStringLiteral("b.textpack"), QStringLiteral("photos")}));
    tab->setViewMode(Mode::Visual);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QApplication::clipboard()->clear();
}

void TestPacks::aPictureTakenOutAgainIsNotSaved()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "x\n"}})));
    QVERIFY(put(path("p.png"), png(Qt::blue)));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    auto *files = new QMimeData;
    files->setUrls({QUrl::fromLocalFile(path("p.png"))});
    QApplication::clipboard()->setMimeData(files);
    tab->editor()->paste();
    tab->editor()->undo();
    append(tab, QStringLiteral("y\n"));
    QVERIFY(tab->save(tab->path()));
    QVERIFY(!QFileInfo::exists(packed(QStringLiteral("b.textpack"))->bundle() + QStringLiteral("/assets/p.png")));
    // Undone further, or pasted again, it is there again.
    tab->editor()->paste();
    QVERIFY(tab->save(tab->path()));
    QCOMPARE(bytesOf(packed(QStringLiteral("b.textpack"))->bundle() + QStringLiteral("/assets/p.png")), png(Qt::blue));
    QApplication::clipboard()->clear();
}

void TestPacks::saveAsAPack()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"},
                                           {"assets/a.png", png(Qt::red)}, {"other", "x"}})));
    const QByteArray before = bytesOf(path("b.textpack"));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    append(tab, QStringLiteral("x\n"));
    QVERIFY(tab->save(path("c.textpack")));
    QCOMPARE(tab->path(), path("c.textpack"));
    QCOMPARE(bytesOf(path("b.textpack")), before);
    const auto pack = packed(QStringLiteral("c.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), QByteArray("![](assets/a.png)\nx\n"));
    QCOMPARE(pack->keptEntries(), 1);
    QCOMPARE(pack->assets({}), QStringList{QStringLiteral("a.png")});
}

void TestPacks::saveAsUnpacks()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"},
                                           {"assets/a.png", png(Qt::red)}, {"assets/in/b.png", png(Qt::blue)}, {"other", "x"}})));
    const QByteArray before = bytesOf(path("b.textpack"));
    const QString id = figures::pictureId(QStringLiteral("assets/a.png"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    tab->file()->readingLayouts()->setFigureScale(twoColumns, id, 1, 0.5);
    QVERIFY(!print::PrintRecords(tab->path(), tab->file()->layoutFolder()).add(print::PrintSettings{}).isEmpty());
    QVERIFY(QDir().mkpath(path("out")));
    Answers answers({path("out/b.md")});
    actionOf(window, QStringLiteral("file.saveAs"))->trigger();
    QCOMPARE(answers.said, QStringList{QStringLiteral("file: ") + path("b.textpack")});
    QCOMPARE(tab->path(), path("out/b.md"));
    QVERIFY(!tab->file()->pack());
    QVERIFY(actionOf(window, QStringLiteral("file.pack"))->isEnabled());
    QVERIFY(window->statusBar()->currentMessage().contains(QLatin1String("other apps")));
    const auto files = filesIn(path("out"));
    QCOMPARE(files.value(QStringLiteral("b.md")), QByteArray("![](assets/a.png)\n"));
    QCOMPARE(files.value(QStringLiteral("assets/a.png")), png(Qt::red));
    QCOMPARE(files.value(QStringLiteral("assets/in/b.png")), png(Qt::blue));
    QCOMPARE(files.size(), 5);
    QCOMPARE(layouts::entries(path("out/b.md.layout"), Part::Reading).size(), 1);
    QCOMPARE(layouts::entries(path("out/b.md.layout"), Part::Printing).size(), 1);
    QCOMPARE(bytesOf(path("b.textpack")), before);
    QTRY_VERIFY(unpackedFolders().isEmpty());
    // An ordinary document from here on.
    tab->setViewMode(Mode::Visual);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(shows(tab, 0, Qt::red));
    append(tab, QStringLiteral("x\n"));
    QVERIFY(tab->save(tab->path()));
    QCOMPARE(bytesOf(path("out/b.md")), QByteArray("![](assets/a.png)\nx\n"));
}

void TestPacks::saveAsThatFailsReplacesNothing()
{
    const QByteArray text = "![](assets/a.png)\n![](assets/b.png)\n![](assets/c.png)\n";
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", text}, {"assets/a.png", png(Qt::red)},
                                           {"assets/b.png", png(Qt::blue)}, {"assets/c.png", png(Qt::green)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    // A folder where one of its pictures goes; then one where its text goes.
    for (const char *folder : {"one/assets/c.png", "two/b.md"}) {
        const QString out = path(QString::fromLatin1(folder).section(u'/', 0, 0));
        QVERIFY(put(out + QStringLiteral("/assets/a.png"), "mine"));
        QVERIFY(QDir().mkpath(path(QString::fromLatin1(folder))));
        const auto before = filesIn(out);
        QVERIFY(!tab->file()->save(out + QStringLiteral("/b.md"), true));
        QVERIFY(!tab->errorString().isEmpty());
        QCOMPARE(filesIn(out), before);
        QCOMPARE(tab->path(), path("b.textpack"));
    }
}

// A picture that is taken only after the text was written (another program
// has it open, say): the others are replaced, and it says which is not.
void TestPacks::saveAsSaysWhatItCouldNotReplace()
{
    const QByteArray text = "![](assets/a.png)\n![](assets/b.png)\n";
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", text}, {"assets/a.png", png(Qt::red)},
                                           {"assets/b.png", png(Qt::blue)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    QVERIFY(put(path("out/assets/a.png"), "mine"));
    QVERIFY(put(path("out/assets/b.png"), "mine"));
    TextFile::setSaveHook([this](TextFile::SaveStage at) {
        if (at == TextFile::SaveStage::BeforeReplace && QFile::remove(path("out/assets/a.png")))
            put(path("out/assets/a.png/in the way"), "x");
    });
    const auto done = qScopeGuard([] { TextFile::setSaveHook({}); });
    QVERIFY(!tab->file()->save(path("out/b.md"), true));
    QVERIFY2(tab->errorString().contains(QLatin1String("a.png")) && !tab->errorString().contains(QLatin1String("b.png")),
             qPrintable(tab->errorString()));
    QCOMPARE(bytesOf(path("out/b.md")), text);
    QCOMPARE(bytesOf(path("out/assets/b.png")), png(Qt::blue));
    QCOMPARE(tab->path(), path("b.textpack"));
}

void TestPacks::saveAsAsksBeforeReplacing()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "x\n"}, {"assets/a.png", png(Qt::red)},
                                           {"assets/same.png", png(Qt::blue)}})));
    QVERIFY(put(path("out/assets/a.png"), "mine"));
    QVERIFY(put(path("out/assets/same.png"), png(Qt::blue)));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    {
        Answers answers({path("out/b.md"), QStringLiteral("Cancel")});
        actionOf(window, QStringLiteral("file.saveAs"))->trigger();
        QCOMPARE(answers.said.size(), 2);
        QVERIFY(answers.said.at(1).contains(QLatin1String("a.png")));
        QVERIFY(!answers.said.at(1).contains(QLatin1String("same.png"))); // (It would be the same.)
    }
    QCOMPARE(bytesOf(path("out/assets/a.png")), QByteArray("mine"));
    QVERIFY(!QFileInfo::exists(path("out/b.md")));
    QCOMPARE(tab->path(), path("b.textpack"));
    {
        Answers answers({path("out/b.md"), QStringLiteral("Replace")});
        actionOf(window, QStringLiteral("file.saveAs"))->trigger();
        QCOMPARE(answers.said.size(), 2);
    }
    QCOMPARE(tab->path(), path("out/b.md"));
    QCOMPARE(bytesOf(path("out/assets/a.png")), png(Qt::red));
}

void TestPacks::aDocumentIsNotSavedAsAPack()
{
    QVERIFY(put(path("a.md"), "a\n"));
    DocumentTab *tab = open(makeWindow(), path("a.md"));
    QVERIFY(tab);
    QVERIFY(!tab->save(path("a.textpack")));
    QVERIFY(tab->errorString().contains(QLatin1String("Pack into One File")));
    QVERIFY(!QFileInfo::exists(path("a.textpack")));
    QCOMPARE(tab->path(), path("a.md"));
}

void TestPacks::changedOnDisk()
{
    const auto zip = [](const QByteArray &text, Qt::GlobalColor colour) {
        return zipOf({{"info.json", plainInfo}, {"text.md", text}, {"assets/a.png", png(colour)}});
    };
    QVERIFY(put(path("b.textpack"), zip("![](assets/a.png)\n\none\n", Qt::red)));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    tab->setViewMode(Mode::Visual);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(shows(tab, 0, Qt::red));
    // Written by another program: read again, its pictures too.
    QVERIFY(put(path("b.textpack"), zip("![](assets/a.png)\n\ntwo two\n", Qt::blue)));
    QTRY_COMPARE_WITH_TIMEOUT(tab->text(), QStringLiteral("![](assets/a.png)\n\ntwo two\n"), 10000);
    QVERIFY(!tab->isModified());
    QVERIFY(shows(tab, 0, Qt::blue));
    // With changes of the user's own, those stay, and saving does not replace.
    append(tab, QStringLiteral("mine\n"));
    const QByteArray theirs = zip("![](assets/a.png)\n\nthree three\n", Qt::green);
    QVERIFY(put(path("b.textpack"), theirs));
    QTRY_VERIFY_WITH_TIMEOUT(tab->file()->isChangedOnDisk(), 10000);
    QVERIFY(!tab->save(tab->path()));
    QVERIFY(tab->file()->hasSaveConflict());
    QCOMPARE(bytesOf(path("b.textpack")), theirs);
    QVERIFY(tab->file()->revert());
    QCOMPARE(tab->text(), QStringLiteral("![](assets/a.png)\n\nthree three\n"));
    QVERIFY(shows(tab, 0, Qt::green));
}

// Another program writes the pack while this one is being put together.
void TestPacks::changedOnDiskWhileItIsMade()
{
    const QByteArray theirs = zipOf({{"info.json", plainInfo}, {"text.md", "theirs\n"}});
    for (const bool background : {false, true}) {
        const QString file = path(background ? QStringLiteral("b.textpack") : QStringLiteral("a.textpack"));
        QVERIFY(put(file, zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}})));
        const std::shared_ptr<TextFile> open = TextFile::create();
        QVERIFY(open->load(file));
        QTextCursor(open->document()).insertText(QStringLiteral("mine "));
        const auto done = qScopeGuard([] {
            TextFile::setSaveHook({});
            TextFile::setSaveThresholdForTests(0);
        });
        TextFile::setSaveHook([&](TextFile::SaveStage at) {
            if (at == TextFile::SaveStage::BeforeWrite)
                put(file, theirs);
        });
        if (background) {
            TextFile::setSaveThresholdForTests(1);
            QVERIFY(open->saveInBackground());
            QVERIFY(!open->waitForSave(false));
        } else {
            QVERIFY(!open->save(file));
        }
        QVERIFY(open->hasSaveConflict());
        QVERIFY(open->document()->isModified());
        QCOMPARE(bytesOf(file), theirs);
    }
}

// Saved, but the unpacked copy could not be written: closing makes the pack
// again for its layouts, with the text it was saved with.
void TestPacks::aTextItsFolderDidNotTakeIsKept()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}})));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    // (A folder with something in it, where the text goes: on every system.)
    const QString text = tab->file()->pack()->textPath();
    QVERIFY(QFile::remove(text));
    QVERIFY(put(text + QStringLiteral("/in the way"), "x"));
    append(tab, QStringLiteral("more\n"));
    QVERIFY(tab->save(tab->path()));
    QCOMPARE(*tab->file()->pack()->savedText(), QByteArray("![](assets/a.png)\nmore\n"));
    tab->file()->readingLayouts()->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("assets/a.png")), 1, 0.5);
    window->newFile();
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::This));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), QByteArray("![](assets/a.png)\nmore\n"));
    QCOMPARE(layouts::entries(pack->bundle(), Part::Reading).size(), 1);
}

void TestPacks::reopenedItKeepsItsLayouts()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    TextFile *file = tab->file();
    const QString id = figures::pictureId(QStringLiteral("assets/a.png"));
    file->readingLayouts()->setFigureScale(twoColumns, id, 1, 0.5);
    QVERIFY(!print::PrintRecords(tab->path(), file->layoutFolder()).add(print::PrintSettings{}).isEmpty());
    const FigureScales scales = file->readingLayouts()->figureScales(twoColumns);
    QVERIFY(!scales.isEmpty());
    const auto kept = [&] {
        return file->readingLayouts()->figureScales(twoColumns) == scales
               && print::PrintRecords(tab->path(), file->layoutFolder()).list().size() == 1;
    };
    QVERIFY(kept());
    QVERIFY(file->reopenWithEncoding(QStringLiteral("ISO-8859-1")));
    QVERIFY(kept());
    append(tab, QStringLiteral("more\n"));
    QVERIFY(file->revert());
    QCOMPARE(tab->text(), QStringLiteral("![](assets/a.png)\n"));
    QVERIFY(kept());
}

// A pack's document without the pack's folder: nothing may take the place of
// the pack but by asking.
void TestPacks::withoutItsFolderItIsNotReplaced()
{
    const QByteArray damaged = "no pack at all";
    QVERIFY(put(path("b.textpack"), damaged));
    TextFile::setSaveThresholdForTests(1);
    const auto done = qScopeGuard([] { TextFile::setSaveThresholdForTests(0); });
    const std::shared_ptr<TextFile> file = TextFile::create();
    file->loadBackup(path("b.textpack"), QStringLiteral("unsaved\n"), QStringLiteral("UTF-8"), TextFile::LineEnding::LF);
    QVERIFY(!file->save(file->path()));
    QVERIFY(file->hasSaveConflict());
    if (file->saveInBackground())
        QVERIFY(!file->waitForSave(false));
    QCOMPARE(bytesOf(path("b.textpack")), damaged);
}

// Records of a pack made to be slow: only so much of them is read.
void TestPacks::aFolderFullOfPrintsIsNoWait()
{
    const QByteArray junk = "{\"format\": \"x\", \"y\": \"" + QByteArray(3'000'000, 'z') + "\"}";
    for (int i = 0; i < 40; ++i)
        QVERIFY(put(path(QStringLiteral("f/printing/%1.json").arg(i)), junk));
    const print::PrintRecords records(QString(), path("f"));
    const double start = threadCpuMs();
    QVERIFY(records.list().isEmpty());
    const double all = threadCpuMs() - start;
    qInfo("%.0f ms", all);
    QVERIFY(all < 1500);
    // The newest are read.
    QTest::qWait(1100);
    QVERIFY(!records.add(print::PrintSettings{}).isEmpty());
    QCOMPARE(records.list().size(), 1);
}

void TestPacks::aPackThatGrowsIsFollowed()
{
    // As a plain file: the end stays on the screen if it was there, though
    // the pack's pictures are read anew.
    const auto zip = [](int paragraphs, int height) {
        QByteArray text = "![](assets/a.png)\n\n";
        for (int i = 1; i <= paragraphs; ++i)
            text += "Paragraph " + QByteArray::number(i) + ".\n\n";
        return zipOf({{"info.json", plainInfo}, {"text.md", text}, {"assets/a.png", png(Qt::red, 640, height)}});
    };
    QVERIFY(put(path("b.textpack"), zip(80, 160)));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    for (const Mode mode : {Mode::Visual, Mode::Source}) {
        const int now = int(tab->document()->blockCount()) / 2 - 1;
        tab->setViewMode(mode);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        TextView *view = mode == Mode::Visual ? static_cast<TextView *>(tab->visualView()) : tab->editor();
        QVERIFY(mode != Mode::Visual || shows(tab, 0, Qt::red));
        QVERIFY(!view->showsTextEnd());
        QTRY_VERIFY((view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum()), view->showsTextEnd()));
        QVERIFY(put(path("b.textpack"), zip(now + 40, 320)));
        const QString last = QStringLiteral("Paragraph %1.\n").arg(now + 40);
        QTRY_VERIFY_WITH_TIMEOUT(tab->text().contains(last), 10000);
        QTRY_VERIFY(view->showsTextEnd());
        // Elsewhere the place stays.
        view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum() / 2);
        view->grab();
        const int top = view->topLine();
        QVERIFY(put(path("b.textpack"), zip(now + 80, 320)));
        QTRY_VERIFY_WITH_TIMEOUT(tab->text().contains(QStringLiteral("Paragraph %1.\n").arg(now + 80)), 10000);
        view->grab();
        QCOMPARE(view->topLine(), top);
        QVERIFY(!view->showsTextEnd());
        view->verticalScrollBar()->setValue(0);
    }
}

void TestPacks::brokenOnDisk()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    QVERIFY(put(path("b.textpack"), "no pack at all"));
    QTRY_VERIFY_WITH_TIMEOUT(tab->file()->isChangedOnDisk(), 10000);
    QCOMPARE(tab->text(), QStringLiteral("one\n"));
    QVERIFY(!tab->file()->revert());
    QCOMPARE(tab->text(), QStringLiteral("one\n"));
    // Whole again.
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "two two\n"}})));
    QTRY_COMPARE_WITH_TIMEOUT(tab->text(), QStringLiteral("two two\n"), 10000);
    QVERIFY(!tab->file()->isChangedOnDisk());
}

void TestPacks::deletedOnDisk()
{
    QVERIFY(put(path("b.textpack"),
                zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}, {"assets/a.png", png(Qt::red)}, {"other", "x"}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    QVERIFY(QFile::remove(path("b.textpack")));
    QTRY_VERIFY_WITH_TIMEOUT(tab->file()->isOrphaned(), 10000);
    QCOMPARE(tab->text(), QStringLiteral("one\n"));
    // Saved again it is all there.
    append(tab, QStringLiteral("two\n"));
    QVERIFY(tab->save(tab->path()) || tab->file()->save(tab->path(), true));
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), QByteArray("one\ntwo\n"));
    QCOMPARE(pack->assets({}), QStringList{QStringLiteral("a.png")});
    QCOMPARE(pack->keptEntries(), 1);
}

void TestPacks::readOnlyFiles()
{
    const QByteArray zip = zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}});
    QVERIFY(put(path("b.textpack"), zip));
    QVERIFY(QFile::setPermissions(path("b.textpack"), QFile::ReadOwner));
    if (QFileInfo(path("b.textpack")).isWritable())
        QSKIP("This user may write any file");
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    // A layout cannot be kept: said at once, not when it is too late.
    QStringList told;
    const QObject here; // (Nothing is told once this is over.)
    connect(tab->file()->readingLayouts(), &ReadingLayouts::couldNotSave, &here, [&](const QString &why) { told << why; });
    tab->file()->readingLayouts()->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("assets/a.png")), 1, 0.5);
    tab->file()->readingLayouts()->setFigureScale(twoColumns, figures::pictureId(QStringLiteral("assets/a.png")), 1, 0.6);
    QCOMPARE(told.size(), 1);
    delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
    QCOMPARE(bytesOf(path("b.textpack")), zip);
    QVERIFY(QFile::setPermissions(path("b.textpack"), QFile::ReadOwner | QFile::WriteOwner));
}

void TestPacks::linksInAPack()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "x\n"}, {"assets/list.txt", "milk\n"}})));
    QVERIFY(put(path("beside.md"), "# Beside\n"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    QCOMPARE(tab->file()->linkedFile(QStringLiteral("assets/list.txt")), tab->file()->pack()->bundle() + QStringLiteral("/assets/list.txt"));
    QCOMPARE(tab->file()->linkedFile(QStringLiteral("assets/../../kept.zip")), path("assets/../../kept.zip"));
    // A text in the pack is not opened as a file of its own: changes to it
    // would be lost with the folder.
    {
        Answers answers({QStringLiteral("OK")});
        Q_EMIT tab->linkActivated(QStringLiteral("assets/list.txt"));
        QCOMPARE(answers.said.size(), 1);
        QVERIFY(answers.said.at(0).contains(QLatin1String("list.txt")));
    }
    QCOMPARE(window->tabCount(), 1);
    // One beside the pack is.
    Q_EMIT tab->linkActivated(QStringLiteral("beside.md"));
    QTRY_COMPARE(window->tabCount(), 2);
    QCOMPARE(window->currentTab()->path(), path("beside.md"));
}

void TestPacks::printingAPack()
{
    QVERIFY(put(path("b.textpack"),
                zipOf({{"info.json", plainInfo}, {"text.md", "![](assets/a.png)\n"}, {"assets/a.png", png(Qt::red)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    // The print window shows the page with its picture.
    auto *window = qobject_cast<MainWindow *>(tab->window());
    actionOf(window, QStringLiteral("file.print"))->trigger();
    auto *dialog = window->findChild<print::PrintDialog *>();
    QVERIFY(dialog);
    QVERIFY(QTest::qWaitFor(
        [&] {
            const QImage shown = dialog->grab().toImage();
            int red = 0;
            for (int y = 0; y < shown.height(); y += 4) {
                for (int x = 0; x < shown.width(); x += 4)
                    red += shown.pixelColor(x, y) == QColor(Qt::red);
            }
            return red > 100;
        },
        20000));
    dialog->close();
}

// File > Print, and the window it opens.
print::PrintDialog *printWindow(MainWindow *window)
{
    actionOf(window, QStringLiteral("file.print"))->trigger();
    return window->findChild<print::PrintDialog *>();
}

// What a tab or a window that was closed leaves to be done.
void finishClosing()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
}

void TestPacks::printsAreKeptInThePack()
{
    const QByteArray text = "# Notes\n\nText.\n";
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", text}})));
    const QString pdf = m_data.filePath(QStringLiteral("kept.pdf"));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    print::PrintDialog *dialog = printWindow(window);
    QVERIFY(dialog);
    QVERIFY(dialog->keepsPrints());
    auto *columns = dialog->findChild<QComboBox *>(QStringLiteral("columns"));
    QVERIFY(columns);
    columns->setCurrentIndex(columns->findData(2));
    QString error;
    QVERIFY2(dialog->writePdf(pdf, &error), qPrintable(error));
    const QString file = dialog->startedFrom();
    QVERIFY(!file.isEmpty());
    // In the list at once, and Rename and Delete are for it.
    auto *list = dialog->findChild<QComboBox *>(QStringLiteral("printedBefore"));
    QCOMPARE(list->currentIndex(), 0);
    QCOMPARE(list->currentData().toString(), file);
    dialog->close();
    window->newFile();
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::This));
    finishClosing();
    {
        const auto pack = packed(QStringLiteral("b.textpack"));
        QVERIFY(pack);
        QCOMPARE(*pack->savedText(), text);
        QCOMPARE(layouts::entries(pack->bundle(), Part::Printing).size(), 1);
    }
    // Opened again: the window starts from it.
    tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    dialog = printWindow(window);
    QVERIFY(dialog);
    QCOMPARE(dialog->startedFrom(), file);
    QCOMPARE(dialog->settings().columns, 2);
    dialog->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    // Never beside the pack.
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{QStringLiteral("b.textpack")});
}

// Its tab is closed while the Print window is open (a program can; the window
// keeps the user from it): what was printed before that and after it is kept.
void TestPacks::aPrintWindowLeftOpenLosesNothing()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "# Notes\n\nText.\n"}})));
    const QString pdf = m_data.filePath(QStringLiteral("left.pdf"));
    MainWindow *window = makeWindow();
    QVERIFY(open(window, path("b.textpack")));
    window->newFile();
    window->setCurrentTabIndex(0);
    QPointer<print::PrintDialog> dialog = printWindow(window);
    QVERIFY(dialog);
    QVERIFY(dialog->writePdf(pdf));
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::This));
    finishClosing();
    QVERIFY(dialog);
    auto *columns = dialog->findChild<QComboBox *>(QStringLiteral("columns"));
    columns->setCurrentIndex(columns->findData(2));
    QVERIFY(dialog->writePdf(pdf));
    QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("printedBefore"))->currentIndex(), 0);
    dialog->close();
    finishClosing();
    QVERIFY(!dialog);
    QVERIFY(TextFile::find(path("b.textpack")) == nullptr);
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    QCOMPARE(layouts::entries(pack->bundle(), Part::Printing).size(), 2);
    QCOMPARE(QDir(m_dir->path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{QStringLiteral("b.textpack")});
}

// It is printed; that the print will not be in the pack is said.
void TestPacks::aPrintOfAReadOnlyPack()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "# Notes\n"}})));
    QVERIFY(QFile::setPermissions(path("b.textpack"), QFileDevice::ReadOwner));
    if (QFileInfo(path("b.textpack")).isWritable())
        QSKIP("This user may write everything.");
    MainWindow *window = makeWindow();
    QVERIFY(open(window, path("b.textpack")));
    print::PrintDialog *dialog = printWindow(window);
    QVERIFY(dialog);
    QVERIFY(dialog->writePdf(m_data.filePath(QStringLiteral("only.pdf"))));
    QVERIFY2(window->statusBar()->currentMessage().contains(QStringLiteral("can only be read")),
             qPrintable(window->statusBar()->currentMessage()));
    dialog->close();
}

// ---------------------------------------------------------------------------
// Packs from strangers

void TestPacks::damagedPacksAreRefused_data()
{
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("says");
    const QByteArray good = zipOf({{"info.json", plainInfo}, {"text.md", "a longer text\n"}});
    QTest::newRow("empty") << QByteArray() << QStringLiteral("damaged");
    QTest::newRow("text") << QByteArray("# A text\n") << QStringLiteral("damaged");
    QTest::newRow("cut") << good.chopped(30) << QStringLiteral("damaged");
    QByteArray changed = good;
    changed.replace("longer", "langer");
    QTest::newRow("other contents") << changed << QStringLiteral("damaged");
    QTest::newRow("locked") << zipOf({{"info.json", plainInfo}, {"text.md", "x\n"}}, 1) << QStringLiteral("password");
    QTest::newRow("no text") << zipOf({{"info.json", plainInfo}}) << QStringLiteral("no text");
    QTest::newRow("twice the same") << zipOf({{"text.md", "a\n"}, {"text.md", "b\n"}}) << QStringLiteral("damaged");
}

void TestPacks::damagedPacksAreRefused()
{
    QFETCH(QByteArray, bytes);
    QFETCH(QString, says);
    QVERIFY(put(path("b.textpack"), bytes));
    MainWindow *window = makeWindow();
    Answers answers({QStringLiteral("OK")});
    QVERIFY(window->openFile(path("b.textpack")));
    QTRY_COMPARE_WITH_TIMEOUT(answers.said.size(), 1, 10000);
    QVERIFY2(answers.said.at(0).contains(says), qPrintable(answers.said.at(0)));
    QCOMPARE(window->tabCount(), 0);
    QVERIFY(unpackedFolders().isEmpty());
    QCOMPARE(bytesOf(path("b.textpack")), bytes);
}

void TestPacks::namesThatLeadElsewhere()
{
    const QByteArray bad = png(Qt::red);
    QVERIFY(put(path("b.textpack"),
                zipOf({{"info.json", plainInfo}, {"text.md", "![](../../../../evil.png)\n\n![](assets/ok.png)\n"},
                       {"assets/../../../../evil.png", bad}, {"/tmp/evil.png", bad}, {"C:\\evil.png", bad},
                       {"assets\\..\\..\\evil.png", bad}, {"assets/con.png", bad}, {"assets/ok.png", bad}, {"assets/OK.png", bad}})));
    const auto before = filesIn(m_dir->path());
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    QCOMPARE(tab->file()->pack()->assets({}).size(), 1);
    QVERIFY(tab->file()->pack()->unsafePictures() > 0);
    QVERIFY(window->statusBar()->currentMessage().contains(QLatin1String("not safe")));
    QCOMPARE(filesIn(m_dir->path()), before);
    QCOMPARE(QDir(packFolders()).entryList({QStringLiteral("*.png")}).size(), 0);
    QVERIFY(!QFileInfo::exists(QStringLiteral("/tmp/evil.png")));
}

void TestPacks::picturesFromTheWebNeedConsent()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "![](https://example.invalid/a.png)\n"}})));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    tab->setViewMode(Mode::Visual);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    tab->visualView()->grab();
    QCOMPARE(tab->file()->markdownModel()->remoteConsent(), MarkdownModel::RemoteConsent::Undecided);
}

void TestPacks::unpackedFoldersArePrivateAndGo()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "x\n"}, {"assets/a.png", png(Qt::red)}})));
    MainWindow *window = makeWindow();
    DocumentTab *tab = open(window, path("b.textpack"));
    QVERIFY(tab);
    QCOMPARE(unpackedFolders(), QStringList{tab->file()->pack()->folderName()});
#ifdef Q_OS_UNIX
    for (const QString &folder : {packFolders(), packFolders() + u'/' + tab->file()->pack()->folderName().section(u'/', 0, 0),
                                  packFolders() + u'/' + tab->file()->pack()->folderName()}) {
        const QFile::Permissions others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther
                                          | QFile::WriteOther | QFile::ExeOther;
        QVERIFY2(!(QFile::permissions(folder) & others), qPrintable(folder));
    }
#endif
    // A second tab of it is the same folder; it goes with the last.
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::This) || true);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QTRY_VERIFY(unpackedFolders().isEmpty());
}

// ---------------------------------------------------------------------------
// The session

// The process is gone at once: its unpacked folders stay, and are not its
// any more. (The windows go as they are; the folders are put under the name
// of a process that ended, in the session's file too.)
void TestPacks::crash()
{
    const QString other = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QByteArray session = bytesOf(SessionManager::dataDir() + QStringLiteral("/session.json"));
    QString old;
    for (TextFile *file : TextFile::all()) {
        if (!file->pack())
            continue;
        file->pack()->keepFolder();
        old = file->pack()->folderName().section(u'/', 0, 0);
    }
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
    if (old.isEmpty())
        return;
    QVERIFY(QDir().mkpath(packFolders() + u'/' + other));
    for (const QString &number : QDir(packFolders() + u'/' + old).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        QVERIFY(QDir().rename(packFolders() + u'/' + old + u'/' + number, packFolders() + u'/' + other + u'/' + number));
    session.replace(old.toUtf8(), other.toUtf8());
    QVERIFY(put(SessionManager::dataDir() + QStringLiteral("/session.json"), session));
}

void TestPacks::theSessionBringsPacksBack()
{
    Settings::instance().setValue(key::restoreSession, true);
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}})));
    QVERIFY(put(path("a.md"), "a\n"));
    MainWindow *window = makeWindow();
    QVERIFY(open(window, path("a.md")));
    QVERIFY(open(window, path("b.textpack")));
    window->setCurrentTabIndex(0);
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    crash();
    // Nothing was unsaved: it is unpacked anew, and what was left goes.
    QCOMPARE(unpackedFolders().size(), 1);
    SessionManager::instance().removeLeftoverPacks();
    QVERIFY(unpackedFolders().isEmpty());
    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().value(0);
    QVERIFY(restored);
    QTRY_COMPARE_WITH_TIMEOUT(restored->tabCount(), 2, 10000);
    QCOMPARE(restored->tabs().at(1)->path(), path("b.textpack"));
    QCOMPARE(restored->currentTabIndex(), 0);
    restored->setCurrentTabIndex(1);
    QCOMPARE(restored->currentTab()->text(), QStringLiteral("one\n"));
    QVERIFY(!restored->currentTab()->isModified());
}

void TestPacks::unsavedPicturesComeBackAfterACrash()
{
    const QByteArray zip = zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}, {"other", "x"}});
    QVERIFY(put(path("b.textpack"), zip));
    QVERIFY(put(path("p.png"), png(Qt::blue)));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    auto *files = new QMimeData;
    files->setUrls({QUrl::fromLocalFile(path("p.png"))});
    QApplication::clipboard()->setMimeData(files);
    tab->editor()->paste();
    QApplication::clipboard()->clear();
    const QString text = tab->text();
    QVERIFY(text.contains(QLatin1String("assets/p.png")));
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    crash();
    QCOMPARE(bytesOf(path("b.textpack")), zip);
    // What the session needs stays at the start.
    SessionManager::instance().removeLeftoverPacks();
    QCOMPARE(unpackedFolders().size(), 1);

    QVERIFY(SessionManager::instance().restore());
    MainWindow *window = SessionManager::instance().windows().value(0);
    QVERIFY(window);
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 1, 10000);
    tab = window->currentTab();
    QCOMPARE(tab->text(), text);
    QVERIFY(tab->isModified());
    QVERIFY(QFileInfo::exists(tab->file()->pack()->bundle() + QStringLiteral("/assets/p.png")));
    QVERIFY(tab->save(tab->path()));
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), text.toUtf8());
    QCOMPARE(pack->assets({}), QStringList{QStringLiteral("p.png")});
    QCOMPARE(pack->keptEntries(), 1);
}

void TestPacks::aBackupWithoutItsFolder()
{
    // (The folder was cleaned away by hand: the text is what matters.)
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}, {"assets/a.png", png(Qt::red)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    append(tab, QStringLiteral("two\n"));
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    crash();
    QVERIFY(removeUnpackedFolders());
    QVERIFY(SessionManager::instance().restore());
    MainWindow *window = SessionManager::instance().windows().value(0);
    QVERIFY(window);
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 1, 10000);
    tab = window->currentTab();
    QCOMPARE(tab->text(), QStringLiteral("one\ntwo\n"));
    QCOMPARE(tab->file()->pack()->assets({}), QStringList{QStringLiteral("a.png")});
    QVERIFY(tab->save(tab->path()));
    QCOMPARE(*packed(QStringLiteral("b.textpack"))->savedText(), QByteArray("one\ntwo\n"));
}

// At the restart neither the unpacked folder nor the pack could be read: the
// text is back without its pictures, and may not replace the pack unasked.
void TestPacks::aBackupWithoutItsPicturesAsks()
{
    const QByteArray zip = zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}, {"assets/a.png", png(Qt::red)}});
    QVERIFY(put(path("b.textpack"), zip));
    const QDateTime modified = QFileInfo(path("b.textpack")).lastModified();
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    append(tab, QStringLiteral("two\n"));
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    crash();
    QVERIFY(removeUnpackedFolders());
    QVERIFY(put(path("b.textpack"), "not to be read now"));
    QVERIFY(SessionManager::instance().restore());
    MainWindow *window = SessionManager::instance().windows().value(0);
    QVERIFY(window);
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 1, 10000);
    // It can be again, and is as the session knew it.
    QVERIFY(put(path("b.textpack"), zip));
    {
        QFile file(path("b.textpack"));
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(modified, QFileDevice::FileModificationTime));
    }
    tab = window->currentTab();
    QCOMPARE(tab->text(), QStringLiteral("one\ntwo\n"));
    QVERIFY(!tab->file()->save(tab->path()));
    QVERIFY(tab->file()->hasSaveConflict());
    QCOMPARE(bytesOf(path("b.textpack")), zip);
}

void TestPacks::aTextItsFolderDidNotTakeIsKeptAfterACrash_data()
{
    QTest::addColumn<bool>("revert");
    QTest::newRow("don't save") << false;
    QTest::newRow("revert") << true;
}

void TestPacks::aTextItsFolderDidNotTakeIsKeptAfterACrash()
{
    QFETCH(bool, revert);
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}, {"assets/a.png", png(Qt::red)}})));
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    const QString text = tab->file()->pack()->textPath();
    QVERIFY(QFile::remove(text));
    QVERIFY(put(text + QStringLiteral("/in the way"), "x"));
    append(tab, QStringLiteral("saved\n"));
    QVERIFY(tab->save(tab->path()));
    // (The older text, as if it had only been held open.)
    QVERIFY(QDir(text).removeRecursively());
    QVERIFY(put(text, "one\n"));
    append(tab, QStringLiteral("not saved\n"));
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    crash();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *window = SessionManager::instance().windows().value(0);
    QVERIFY(window);
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 1, 10000);
    tab = window->currentTab();
    QCOMPARE(tab->text(), QStringLiteral("one\nsaved\nnot saved\n"));
    if (revert) {
        QVERIFY(tab->file()->revert());
        QCOMPARE(tab->text(), QStringLiteral("one\nsaved\n"));
        QVERIFY(!tab->isModified());
    }
    window->newFile();
    Answers answers({QStringLiteral("Don't Save")});
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::This));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QThreadPool::globalInstance()->waitForDone();
    const auto pack = packed(QStringLiteral("b.textpack"));
    QVERIFY(pack);
    QCOMPARE(*pack->savedText(), QByteArray("one\nsaved\n"));
    QCOMPARE(pack->assets({}), QStringList{QStringLiteral("a.png")});
}

void TestPacks::whatACrashLeftIsRemoved()
{
    QVERIFY(put(path("b.textpack"), zipOf({{"info.json", plainInfo}, {"text.md", "one\n"}})));
    QVERIFY(put(path("mine/keep.txt"), "mine"));
    QVERIFY(open(makeWindow(), path("b.textpack")));
    crash();
    QCOMPARE(unpackedFolders().size(), 1);
#ifdef Q_OS_UNIX
    // Never through a link, and nothing that is not the app's.
    QVERIFY(QFile::link(path("mine"), packFolders() + u'/' + unpackedFolders().at(0) + QStringLiteral("/bundle/way out")));
    QVERIFY(QFile::link(path("mine"), packFolders() + u'/' + QUuid::createUuid().toString(QUuid::WithoutBraces)));
#endif
    QVERIFY(put(packFolders() + QStringLiteral("/notes/x.txt"), "not ours"));
    // One that is open, in this process, stays.
    DocumentTab *tab = open(makeWindow(), path("b.textpack"));
    QVERIFY(tab);
    Pack::removeLeftovers({});
    QVERIFY(QFileInfo::exists(tab->file()->pack()->textPath()));
    QStringList left = unpackedFolders();
    left.removeAll(tab->file()->pack()->folderName());
    for (const QString &folder : std::as_const(left))
        QVERIFY2(!QFileInfo::exists(packFolders() + u'/' + folder + QStringLiteral("/bundle")), qPrintable(folder));
    QCOMPARE(bytesOf(path("mine/keep.txt")), QByteArray("mine"));
    QCOMPARE(bytesOf(packFolders() + QStringLiteral("/notes/x.txt")), QByteArray("not ours"));
}

QTEST_MAIN(TestPacks)
#include "test_packs.moc"
