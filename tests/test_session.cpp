// Session restore, crash recovery, recent files and auto save. Settings and the session data
// directory live in a temporary directory; modal prompts are watched by a
// timer that answers Discard and counts them.
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "MainWindow.h"
#include "SaveGate.h"
#include "Session.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "WelcomeView.h"
#include "editor/TextView.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSemaphore>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <thread>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/stat.h>
#endif

using namespace vn;
using Mode = DocumentTab::ViewMode;

class TestSession : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void roundTrip();
    void crashRecovery();
    void discardedTabIsNotRecovered();
    void closeOthersDropsBackupsAtOnce();
    void unchangedBackupIsNotRewritten();
    void restoredBackupIsNotRewritten();
    void restoredTabsAreReadWhenShown();
    void neverShownTabsKeepTheirSession();
    void viewOnlyTabComesBackAsItWasLeft();
    void everyTabComesBackInItsColumns();
    void tabsOfAnOldSessionStartInScroll();
    void viewOnlyTabOfAnOldSessionStartsAsANewOne();
    void plainTextTabOfAnOldSessionIgnoresStartIn();
    void viewOnlyLayoutChangeIsBackedUp();
    void needingATabsTextReadsIt();
    void deferredTabsMoveAndCopy();
    void fileGoneBeforeItsTabIsShown();
    void backupIsWrittenOffTheWindowThread();
    void bigDocumentIsBackedUpAfterPause();
    void deferredBigDocumentDoesNotRewriteSession();
    void sessionNeverReferencesUnwrittenBackup();
    void bigDocumentIsBackedUpAtQuitDuringPause();
    void bigDocumentBesideASmallOneIsBackedUpWithoutMoreEdits();
    void editDuringBackupIsBackedUpNext();
    void saveSessionWaitsForBackup();
    void quitDuringBackupLeavesNoBackup();
    void quitPrompts();
    void recoveryOff();
    void recentFiles();
    void welcomeFollowsRecentFiles();
    void encodingNameIsRestored();
    void indentationIsRestored();
    void missingFileIsSkipped();
    void bigFilesRestoreInTheBackground();
    void crashWhileRestoringKeepsTheSession();
    void fileChangedWhileRestoringIsReloaded();
    void closingAWindowWhileRestoring();
    void autoSaveWhileSaving();
    void autoSaveConflict();
    void backupDuringSave();
    void quitDuringSave_data();
    void quitDuringSave();
    void autoSaveAfterDelay();
    void autoSaveOnFocusChange();
    void recoveryDataIsPrivate();
#ifdef Q_OS_UNIX
    // Last: the session stays in its quitting state afterwards.
    void sigtermBacksUp();
#endif

private:
    MainWindow *makeWindow();
    QString write(const QString &name, const QByteArray &content);
    static QByteArray read(const QString &path);
    static void append(DocumentTab *tab, const QString &text);
    static int cursorLine(DocumentTab *tab);
    static QByteArray bigText(const QByteArray &prefix);
    static QStringList pathsOf(EditorGroup *group);
    // The paths session.json lists for its first window, in grid order.
    static QList<QStringList> storedGroups();
    int backupCount() const;
    // `count` backup files, and no write still to be taken over.
    bool backupsWritten(int count) const;
    // The backup session.json lists for its first window's first tab.
    static QString storedBackup();
    void closeWindows();

    QTemporaryDir m_dir;
    QTimer m_watcher;
    // For the tests holding a backup write in flight.
    std::atomic<bool> m_entered{false};
    QSemaphore m_gate;
    int m_prompts = 0;
    QList<QPointer<MainWindow>> m_made;
};

void TestSession::initTestCase()
{
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
    SessionManager::instance().start();
    connect(&m_watcher, &QTimer::timeout, this, [this] {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        ++m_prompts;
        if (auto *box = qobject_cast<QMessageBox *>(modal); box && box->button(QMessageBox::Discard))
            box->button(QMessageBox::Discard)->click();
        else
            modal->close();
    });
    m_watcher.start(20);
}

void TestSession::init()
{
    QVERIFY(m_dir.isValid());
    m_prompts = 0;
    const QString root = m_dir.filePath(QString::number(QTest::currentTestFailed()) + QTest::currentTestFunction());
    QVERIFY(QDir().mkpath(root));
    Settings::instance().useFile(root + QStringLiteral("/settings.ini"));
    SessionManager::setDataDir(root + QStringLiteral("/data"));
}

void TestSession::cleanup()
{
    TextFile::setSaveThresholdForTests(0);
    SessionManager::setBackupHook({});
    SessionManager::setBigDocumentChars(0);
    // A failed test must not leave the helper waiting.
    m_gate.release(100);
    closeWindows();
}

void TestSession::closeWindows()
{
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    for (const QPointer<MainWindow> &window : std::as_const(m_made))
        delete window.data();
    m_made.clear();
    // Windows closed by quit() are deleted from the event loop; their files
    // stay registered until then.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

MainWindow *TestSession::makeWindow()
{
    auto *window = new MainWindow;
    m_made.append(window);
    window->show();
    return window;
}

QString TestSession::write(const QString &name, const QByteArray &content)
{
    const QString path = m_dir.filePath(QTest::currentTestFunction() + QStringLiteral("-") + name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return path;
}

QByteArray TestSession::read(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void TestSession::append(DocumentTab *tab, const QString &text)
{
    QTextCursor cursor(tab->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
}

int TestSession::cursorLine(DocumentTab *tab)
{
    return tab->editor()->textCursor().blockNumber();
}

// Big enough to load off the GUI thread.
QByteArray TestSession::bigText(const QByteArray &prefix)
{
    QByteArray text;
    for (int i = 0; text.size() < TextFile::largeLoadBytes + 100'000; ++i)
        text += prefix + " line " + QByteArray::number(i) + " with some words to make it longer\n";
    return text;
}

QStringList TestSession::pathsOf(EditorGroup *group)
{
    QStringList paths;
    for (int i = 0; i < group->count(); ++i)
        paths.append(group->tab(i)->path());
    return paths;
}

QList<QStringList> TestSession::storedGroups()
{
    const QJsonObject window = QJsonDocument::fromJson(read(SessionManager::dataDir() + QStringLiteral("/session.json")))
                                   .object()
                                   .value(QStringLiteral("windows"))
                                   .toArray()
                                   .at(0)
                                   .toObject();
    const QJsonArray tabs = window.value(QStringLiteral("tabs")).toArray();
    QList<QStringList> groups;
    const auto collect = [&](const auto &self, const QJsonObject &node) -> void {
        if (node.contains(QStringLiteral("tabs"))) {
            QStringList paths;
            for (const QJsonValue &id : node.value(QStringLiteral("tabs")).toArray())
                paths.append(tabs.at(id.toInt()).toObject().value(QStringLiteral("path")).toString());
            groups.append(paths);
        }
        for (const QJsonValue &child : node.value(QStringLiteral("children")).toArray())
            self(self, child.toObject());
    };
    collect(collect, window.value(QStringLiteral("grid")).toObject().value(QStringLiteral("root")).toObject());
    return groups;
}

int TestSession::backupCount() const
{
    return QDir(SessionManager::dataDir() + QStringLiteral("/backups")).entryList(QDir::Files).size();
}

bool TestSession::backupsWritten(int count) const
{
    return backupCount() == count && !SessionManager::instance().isBackingUp();
}

QString TestSession::storedBackup()
{
    return QJsonDocument::fromJson(read(SessionManager::dataDir() + QStringLiteral("/session.json")))
        .object()
        .value(QStringLiteral("windows"))
        .toArray()
        .at(0)
        .toObject()
        .value(QStringLiteral("tabs"))
        .toArray()
        .at(0)
        .toObject()
        .value(QStringLiteral("backup"))
        .toString();
}

void TestSession::roundTrip()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.md", "one\ntwo\nthree\nfour\n");
    const QString b = write("b.txt", "x\ny\nz\n");
    const QString c = write("c.md", "# c\n\nlast\n");

    MainWindow *w1 = makeWindow();
    QVERIFY(w1->openFile(a));
    QVERIFY(w1->openFile(b));
    w1->tabs().at(0)->setViewMode(Mode::Source);
    w1->tabs().at(0)->goToLine(3);
    w1->tabs().at(1)->goToLine(2);
    w1->tabs().at(1)->setLanguage(QStringLiteral("Markdown"));
    w1->setCurrentTabIndex(0);
    MainWindow *w2 = makeWindow();
    QVERIFY(w2->openFile(c));
    w2->tabs().at(0)->setViewMode(Mode::SourceVisual);
    w2->tabs().at(0)->goToLine(3);

    QVERIFY(SessionManager::instance().quit());
    QCOMPARE(m_prompts, 0);
    closeWindows();
    QVERIFY(QFile::exists(SessionManager::dataDir() + QStringLiteral("/session.json")));

    QVERIFY(SessionManager::instance().restore());
    const QList<MainWindow *> windows = SessionManager::instance().windows();
    QCOMPARE(windows.size(), 2);
    const QList<DocumentTab *> first = windows.at(0)->tabs();
    QCOMPARE(first.size(), 2);
    QCOMPARE(first.at(0)->path(), a);
    QCOMPARE(first.at(1)->path(), b);
    QCOMPARE(windows.at(0)->currentTabIndex(), 0);
    QCOMPARE(first.at(0)->viewMode(), Mode::Source);
    QCOMPARE(cursorLine(first.at(0)), 2);
    // The second tab is read when it is shown.
    QVERIFY(first.at(1)->isDeferred());
    windows.at(0)->setCurrentTabIndex(1);
    QVERIFY(!first.at(1)->isDeferred());
    QCOMPARE(cursorLine(first.at(1)), 1);
    QVERIFY(first.at(1)->languageOverridden());
    QCOMPARE(first.at(1)->definitionName(), QStringLiteral("Markdown"));
    QVERIFY(!first.at(0)->languageOverridden());
    const QList<DocumentTab *> second = windows.at(1)->tabs();
    QCOMPARE(second.size(), 1);
    QCOMPARE(second.at(0)->path(), c);
    QCOMPARE(second.at(0)->viewMode(), Mode::SourceVisual);
    QCOMPARE(cursorLine(second.at(0)), 2);
}

void TestSession::crashRecovery()
{
    const QString f = write("f.txt", "a\r\nb\r\n");
    const QString clean = write("clean.txt", "c\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(f));
    QVERIFY(window->openFile(clean));
    DocumentTab *file = window->tabs().at(0);
    QCOMPARE(file->lineEnding(), DocumentTab::LineEnding::CRLF);
    append(file, QStringLiteral("edit"));
    window->newFile();
    append(window->tabs().at(2), QStringLiteral("scratch"));
    window->newFile(); // Empty untitled: nothing to keep.

    // Backed up shortly after the edits, without quitting.
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(2), 5000);
    QCOMPARE(read(f), QByteArray("a\r\nb\r\n"));
    closeWindows(); // A crash: no close events, no prompts.
    QCOMPARE(m_prompts, 0);

    // Only the unsaved work comes back while restoreSession is off.
    QVERIFY(SessionManager::instance().restore());
    const QList<MainWindow *> windows = SessionManager::instance().windows();
    QCOMPARE(windows.size(), 1);
    const QList<DocumentTab *> tabs = windows.at(0)->tabs();
    QCOMPARE(tabs.size(), 2);
    QCOMPARE(tabs.at(0)->path(), f);
    QVERIFY(tabs.at(0)->isModified());
    QCOMPARE(tabs.at(0)->text(), QStringLiteral("a\nb\nedit"));
    QCOMPARE(tabs.at(0)->lineEnding(), DocumentTab::LineEnding::CRLF);
    QVERIFY(tabs.at(1)->path().isEmpty());
    QVERIFY(tabs.at(1)->isModified());
    QCOMPARE(tabs.at(1)->text(), QStringLiteral("scratch"));

    QVERIFY(tabs.at(0)->save(f));
    QCOMPARE(read(f), QByteArray("a\r\nb\r\nedit"));
}

void TestSession::discardedTabIsNotRecovered()
{
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("keep"));
    window->newFile();
    append(window->tabs().at(1), QStringLiteral("throw away"));
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(2), 5000);

    QVERIFY(window->closeTabs(1, MainWindow::CloseScope::This)); // The watcher discards.
    QCOMPARE(m_prompts, 1);
    QCOMPARE(backupCount(), 1); // Gone at once, not at the next backup.
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    const QList<DocumentTab *> tabs = SessionManager::instance().windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 1);
    QCOMPARE(tabs.at(0)->text(), QStringLiteral("keep"));
}

void TestSession::closeOthersDropsBackupsAtOnce()
{
    MainWindow *window = makeWindow();
    for (const QString &text : {QStringLiteral("keep"), QStringLiteral("drop 1"), QStringLiteral("drop 2")}) {
        window->newFile();
        append(window->tabs().last(), text);
    }
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(3), 5000);

    // One session write for the batch, done before closeTabs returns.
    QVERIFY(window->closeTabs(0, MainWindow::CloseScope::Others)); // The watcher discards.
    QCOMPARE(m_prompts, 2);
    QCOMPARE(window->tabCount(), 1);
    QCOMPARE(backupCount(), 1);
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    const QList<DocumentTab *> tabs = SessionManager::instance().windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 1);
    QCOMPARE(tabs.at(0)->text(), QStringLiteral("keep"));
}

void TestSession::unchangedBackupIsNotRewritten()
{
    auto &session = SessionManager::instance();
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    append(tab, QStringLiteral("one"));
    QVERIFY(session.saveSession().isEmpty());
    const QString name = tab->file()->backupName();
    QVERIFY(!name.isEmpty());
    const QString path = SessionManager::dataDir() + QStringLiteral("/backups/") + name;
    QCOMPARE(read(path), QByteArray("one"));

    // Overwritten behind the session's back, so a rewrite would show.
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("marker");
    }
    QVERIFY(session.saveSession().isEmpty());
    QCOMPARE(read(path), QByteArray("marker"));

    // Edited: written again, under the same name.
    append(tab, QStringLiteral(" two"));
    QVERIFY(session.saveSession().isEmpty());
    QCOMPARE(tab->file()->backupName(), name);
    QCOMPARE(read(path), QByteArray("one two"));

    // Gone (removed as stale or by hand): written again although unchanged.
    QVERIFY(QFile::remove(path));
    QVERIFY(session.saveSession().isEmpty());
    QCOMPARE(read(path), QByteArray("one two"));
}

void TestSession::restoredBackupIsNotRewritten()
{
    auto &session = SessionManager::instance();
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("restored unsaved"));
    QVERIFY(session.saveSession().isEmpty());
    const QString name = window->tabs().at(0)->file()->backupName();
    QVERIFY(!name.isEmpty());
    const QString backupPath = SessionManager::dataDir() + QStringLiteral("/backups/") + name;
#ifdef Q_OS_UNIX
    struct stat before {};
    QVERIFY(::stat(QFile::encodeName(backupPath).constData(), &before) == 0);
#endif
    const QDateTime beforeMtime = QFileInfo(backupPath).lastModified();
    closeWindows();

    // First restore keeps the original backup file untouched.
    QVERIFY(session.restore());
    QCOMPARE(backupCount(), 1);
    QVERIFY(QFile::exists(backupPath));
#ifdef Q_OS_UNIX
    struct stat after {};
    QVERIFY(::stat(QFile::encodeName(backupPath).constData(), &after) == 0);
    QCOMPARE(after.st_ino, before.st_ino);
#endif
    QCOMPARE(QFileInfo(backupPath).lastModified(), beforeMtime);
    QCOMPARE(read(backupPath), QByteArray("restored unsaved"));
    QCOMPARE(session.windows().at(0)->tabs().at(0)->text(), QStringLiteral("restored unsaved"));
    QCOMPARE(session.windows().at(0)->tabs().at(0)->file()->backupName(), name);
    closeWindows();

    // Second restart still restores the same unsaved document.
    QVERIFY(session.restore());
    const QList<DocumentTab *> tabs = session.windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 1);
    QCOMPARE(tabs.at(0)->text(), QStringLiteral("restored unsaved"));
    QVERIFY(tabs.at(0)->isModified());
    QCOMPARE(tabs.at(0)->file()->backupName(), name);
}

// The timer's backup copies the text and leaves the encoding and writing to a
// helper thread: while the helper is held before its first file, the window
// thread is free, nothing is written, and a backup file appears, with the
// session pointing at it, only once the helper is done.
void TestSession::backupIsWrittenOffTheWindowThread()
{
    auto &session = SessionManager::instance();
    m_entered = false;
    m_gate.acquire(m_gate.available());
    QThread *helper = nullptr;
    SessionManager::setBackupHook([&] {
        helper = QThread::currentThread();
        m_entered = true;
        m_gate.acquire();
    });
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    append(tab, QStringLiteral("one\nline two é"));
    QTRY_VERIFY_WITH_TIMEOUT(m_entered.load(), 5000);
    QVERIFY(helper && helper != QThread::currentThread());
    QVERIFY(session.isBackingUp());
    QCOMPARE(backupCount(), 0);
    QVERIFY(storedBackup().isEmpty());
    // The window thread keeps going.
    QTest::qWait(50);
    QVERIFY(session.isBackingUp());

    m_gate.release();
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(1), 5000);
    const QString name = tab->file()->backupName();
    QVERIFY(!name.isEmpty());
    QCOMPARE(storedBackup(), name);
    QCOMPARE(read(SessionManager::dataDir() + QStringLiteral("/backups/") + name), QByteArray("one\nline two \xC3\xA9"));
}

// A big document is copied only after a round without an edit; typing keeps
// postponing it, and the backup holds the latest text.
void TestSession::bigDocumentIsBackedUpAfterPause()
{
    SessionManager::setBigDocumentChars(100);
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    const QString big(200, u'x');
    append(tab, big);
    // Edits keep coming for longer than a round.
    for (int i = 0; i < 6; ++i) {
        QTest::qWait(500);
        append(tab, QStringLiteral("y"));
    }
    QCOMPARE(backupCount(), 0);
    QVERIFY(!SessionManager::instance().isBackingUp());
    // The pause.
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(1), 8000);
    const QString name = tab->file()->backupName();
    QCOMPARE(storedBackup(), name);
    QCOMPARE(read(SessionManager::dataDir() + QStringLiteral("/backups/") + name), (big + QStringLiteral("yyyyyy")).toUtf8());

    // A small document is backed up at the first round, as before.
    SessionManager::setBigDocumentChars(0);
    window->newFile();
    append(window->tabs().at(1), QStringLiteral("small"));
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(2), 3500);
}

// While only a deferred big document is waiting for a typing pause and nothing
// else changed, session.json is not rewritten on every backup round.
void TestSession::deferredBigDocumentDoesNotRewriteSession()
{
    SessionManager::setBigDocumentChars(100);
    const QString path = write("keep.txt", "hello\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(path));
    window->newFile();
    DocumentTab *big = window->tabs().at(1);
    append(big, QString(200, u'x'));
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(SessionManager::dataDir() + QStringLiteral("/session.json")), 6000);
    QTRY_VERIFY_WITH_TIMEOUT(!SessionManager::instance().isBackingUp(), 5000);

    const QString sessionPath = SessionManager::dataDir() + QStringLiteral("/session.json");
    const QByteArray beforeJson = read(sessionPath);
#ifdef Q_OS_UNIX
    struct stat before {};
    QVERIFY(::stat(QFile::encodeName(sessionPath).constData(), &before) == 0);
#endif
    const QDateTime beforeMtime = QFileInfo(sessionPath).lastModified();

    // Keep editing the big document across more than one backup round.
    for (int i = 0; i < 4; ++i) {
        QTest::qWait(800);
        append(big, QStringLiteral("y"));
    }
    QCOMPARE(backupCount(), 0);
    QCOMPARE(read(sessionPath), beforeJson);
#ifdef Q_OS_UNIX
    struct stat after {};
    QVERIFY(::stat(QFile::encodeName(sessionPath).constData(), &after) == 0);
    QCOMPARE(after.st_ino, before.st_ino);
#endif
    QCOMPARE(QFileInfo(sessionPath).lastModified(), beforeMtime);
}

// session.json never names a backup file that is not completely on disk yet,
// even when another tab's backup write is held in flight.
void TestSession::sessionNeverReferencesUnwrittenBackup()
{
    auto &session = SessionManager::instance();
    const auto allReferencedBackupsExist = [&] {
        const QJsonArray windows = QJsonDocument::fromJson(read(SessionManager::dataDir() + QStringLiteral("/session.json")))
                                       .object()
                                       .value(QStringLiteral("windows"))
                                       .toArray();
        for (const QJsonValue &w : windows) {
            for (const QJsonValue &t : w.toObject().value(QStringLiteral("tabs")).toArray()) {
                const QString name = t.toObject().value(QStringLiteral("backup")).toString();
                if (!name.isEmpty() && !QFile::exists(SessionManager::dataDir() + QStringLiteral("/backups/") + name))
                    return false;
            }
        }
        return true;
    };

    m_entered = false;
    m_gate.acquire(m_gate.available());
    std::atomic<int> writes{0};
    SessionManager::setBackupHook([&] {
        if (writes++ == 1) {
            m_entered = true;
            m_gate.acquire();
        }
    });

    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *first = window->tabs().at(0);
    append(first, QStringLiteral("first saved"));
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(1), 5000);
    QVERIFY(allReferencedBackupsExist());

    // Now trigger a second backup and hold it on the helper thread.
    window->newFile();
    DocumentTab *second = window->tabs().at(1);
    append(second, QStringLiteral("second pending"));
    QTRY_VERIFY_WITH_TIMEOUT(m_entered.load(), 5000);
    QVERIFY(session.isBackingUp());
    QVERIFY(allReferencedBackupsExist());
    QCOMPARE(backupCount(), 1);

    m_gate.release();
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(2), 5000);
    QVERIFY(allReferencedBackupsExist());
}

// A big document and a small one edited together, then no more typing: the
// small one goes first, and the big one follows a round later on its own.
void TestSession::bigDocumentBesideASmallOneIsBackedUpWithoutMoreEdits()
{
    SessionManager::setBigDocumentChars(100);
    MainWindow *window = makeWindow();
    window->newFile();
    window->newFile();
    DocumentTab *big = window->tabs().at(0);
    DocumentTab *small = window->tabs().at(1);
    append(big, QString(200, u'x'));
    append(small, QStringLiteral("small"));
    // (Times are generous: the rounds are 2 s apart, on a busy machine too.)
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(SessionManager::dataDir() + QStringLiteral("/backups/") + small->file()->backupName()), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(2), 15000);
    QCOMPARE(read(SessionManager::dataDir() + QStringLiteral("/backups/") + big->file()->backupName()),
             QString(200, u'x').toUtf8());
}

// A quit in the middle of the pause still writes the backup.
void TestSession::bigDocumentIsBackedUpAtQuitDuringPause()
{
    SessionManager::setBigDocumentChars(100);
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    append(tab, QString(200, u'x'));
    QTest::qWait(2500);
    append(tab, QStringLiteral("z"));
    QCOMPARE(backupCount(), 0);
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    QCOMPARE(backupCount(), 1);
    QCOMPARE(read(SessionManager::dataDir() + QStringLiteral("/backups/") + tab->file()->backupName()), (QString(200, u'x') + u'z').toUtf8());
}

// An edit made while a write is in flight is not lost and does not make the
// write stale: the file keeps the text it was copied from (a complete
// backup the session may point at) until the next round replaces it, under
// the same name, with the newest text.
void TestSession::editDuringBackupIsBackedUpNext()
{
    auto &session = SessionManager::instance();
    m_entered = false;
    m_gate.acquire(m_gate.available());
    std::atomic<int> writes{0};
    SessionManager::setBackupHook([&] {
        if (writes++ != 0)
            return;
        m_entered = true;
        m_gate.acquire();
    });
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    append(tab, QStringLiteral("one"));
    QTRY_VERIFY_WITH_TIMEOUT(m_entered.load(), 5000);
    append(tab, QStringLiteral(" two"));
    m_gate.release();
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(1), 5000);
    const QString name = tab->file()->backupName();
    const QString path = SessionManager::dataDir() + QStringLiteral("/backups/") + name;
    QCOMPARE(storedBackup(), name);
    QCOMPARE(read(path), QByteArray("one"));
    QVERIFY(tab->isModified());

    // The next round, a timer period later.
    QTRY_COMPARE_WITH_TIMEOUT(read(path), QByteArray("one two"), 6000);
    QTRY_VERIFY_WITH_TIMEOUT(!session.isBackingUp(), 5000);
    QCOMPARE(writes.load(), 2);
    QCOMPARE(tab->file()->backupName(), name);
    QCOMPARE(storedBackup(), name);
    QCOMPARE(backupCount(), 1);
    // Nothing is left to do: another round would not write again.
    QTest::qWait(2300);
    QCOMPARE(writes.load(), 2);
}

// Whatever saves the session (a forced close, a logout) while a write is in
// flight waits for it, and then finds a complete backup of the text.
void TestSession::saveSessionWaitsForBackup()
{
    auto &session = SessionManager::instance();
    m_entered = false;
    m_gate.acquire(m_gate.available());
    std::atomic<int> writes{0};
    SessionManager::setBackupHook([&] {
        ++writes;
        m_entered = true;
        m_gate.acquire();
    });
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    append(tab, QStringLiteral("typed just now"));
    QTRY_VERIFY_WITH_TIMEOUT(m_entered.load(), 5000);
    QVERIFY(session.isBackingUp());

    std::thread releaser([&] {
        QThread::msleep(300);
        m_gate.release();
    });
    QElapsedTimer elapsed;
    elapsed.start();
    const bool saved = session.saveSession().isEmpty();
    releaser.join();
    QVERIFY(saved);
    QVERIFY(elapsed.elapsed() >= 250); // it waited
    QVERIFY(!session.isBackingUp());
    QCOMPARE(writes.load(), 1); // and did not write the same text again
    const QString name = tab->file()->backupName();
    QVERIFY(!name.isEmpty());
    QCOMPARE(storedBackup(), name);
    QCOMPARE(read(SessionManager::dataDir() + QStringLiteral("/backups/") + name), QByteArray("typed just now"));
    // No temporary file of the write is left beside it.
    QCOMPARE(QDir(SessionManager::dataDir() + QStringLiteral("/backups")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size(), 1);
}

// A quit during a write: the write finishes first, then the discarded text
// is removed, and the finished write cannot put its file back afterwards.
void TestSession::quitDuringBackupLeavesNoBackup()
{
    auto &session = SessionManager::instance();
    m_entered = false;
    m_gate.acquire(m_gate.available());
    SessionManager::setBackupHook([&] {
        m_entered = true;
        m_gate.acquire();
    });
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("thrown away"));
    QTRY_VERIFY_WITH_TIMEOUT(m_entered.load(), 5000);

    std::thread releaser([&] {
        QThread::msleep(300);
        m_gate.release();
    });
    const bool quit = session.quit(); // asks; the watcher discards
    releaser.join();
    QVERIFY(quit);
    QCOMPARE(m_prompts, 1);
    QVERIFY(!session.isBackingUp());
    QCOMPARE(backupCount(), 0);
    QTest::qWait(300);
    QCOMPARE(backupCount(), 0);
    QCOMPARE(QDir(SessionManager::dataDir() + QStringLiteral("/backups")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size(), 0);
}

// A restored session reads only the tab each group shows: the others have
// their path, title and registry entry, and read their file when shown, with
// the view state the session stored.
void TestSession::restoredTabsAreReadWhenShown()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.md", "one\ntwo\nthree\n");
    const QString b = write("b.txt", "x\ny\nz\nw\n");
    const QString c = write("c.md", "# c\n\nlast\nlines\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    QVERIFY(w->openFile(c));
    w->tabs().at(1)->goToLine(3);
    w->tabs().at(2)->setViewMode(Mode::SourceVisual);
    w->tabs().at(2)->goToLine(2);
    w->setCurrentTabIndex(0);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    const QList<DocumentTab *> tabs = restored->tabs();
    QCOMPARE(tabs.size(), 3);
    QVERIFY(!tabs.at(0)->isDeferred());
    QVERIFY(!tabs.at(0)->file()->isDeferred());
    for (int i : {1, 2}) {
        QVERIFY(tabs.at(i)->isDeferred());
        QVERIFY(tabs.at(i)->file()->isDeferred());
        QVERIFY(tabs.at(i)->document()->isEmpty()); // not read
        QVERIFY(!tabs.at(i)->isModified());
    }
    QCOMPARE(tabs.at(1)->path(), b);
    QCOMPARE(tabs.at(2)->displayName(), QFileInfo(c).fileName());
    // Registered, so opening the file finds the tab.
    QCOMPARE(TextFile::find(c).get(), tabs.at(2)->file());
    QVERIFY(restored->openFile(c));
    QCOMPARE(restored->currentTabIndex(), 2);
    QVERIFY(!tabs.at(2)->isDeferred());
    QCOMPARE(restored->tabs().size(), 3);
    QCOMPARE(tabs.at(2)->text(), QStringLiteral("# c\n\nlast\nlines\n"));
    QCOMPARE(tabs.at(2)->viewMode(), Mode::SourceVisual);
    QCOMPARE(cursorLine(tabs.at(2)), 1);
    QVERIFY(tabs.at(2)->isMarkdown());
    QVERIFY(tabs.at(1)->isDeferred());
    restored->setCurrentTabIndex(1);
    QCOMPARE(tabs.at(1)->text(), QStringLiteral("x\ny\nz\nw\n"));
    QCOMPARE(cursorLine(tabs.at(1)), 2);
    QVERIFY(!tabs.at(1)->isModified());
    QCOMPARE(m_prompts, 0);
}

// Quitting, or a crash, with tabs never shown keeps them in the session as
// they were: their view state, language and place in the grid.
void TestSession::neverShownTabsKeepTheirSession()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.md", "one\ntwo\nthree\nfour\n");
    const QString b = write("b.txt", "x\ny\nz\n");
    const QString c = write("c.md", "# c\n\nlast\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    QVERIFY(w->openFile(c));
    w->tabs().at(1)->goToLine(2);
    w->tabs().at(1)->setLanguage(QStringLiteral("Markdown"));
    w->tabs().at(1)->setViewMode(Mode::Visual);
    w->tabs().at(1)->setVisualLocked(true); // View Only.
    w->tabs().at(2)->goToLine(3);
    w->tabs().at(2)->setViewMode(Mode::Source);
    w->setCurrentTabIndex(0);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
    const QByteArray stored = read(SessionManager::dataDir() + QStringLiteral("/session.json"));

    // Restored and saved again (as a crash would) without showing anything.
    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    QVERIFY(restored->tabs().at(1)->isDeferred() && restored->tabs().at(2)->isDeferred());
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    const auto entries = [](const QByteArray &json) {
        return QJsonDocument::fromJson(json)
            .object()
            .value(QStringLiteral("windows"))
            .toArray()
            .at(0)
            .toObject()
            .value(QStringLiteral("tabs"))
            .toArray();
    };
    const QJsonArray before = entries(stored);
    const QJsonArray after = entries(read(SessionManager::dataDir() + QStringLiteral("/session.json")));
    QCOMPARE(after.size(), 3);
    for (int i : {1, 2})
        QCOMPARE(after.at(i).toObject(), before.at(i).toObject());
    QVERIFY(restored->tabs().at(1)->isDeferred() && restored->tabs().at(2)->isDeferred());
    // Quitting the same way.
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
    QCOMPARE(entries(read(SessionManager::dataDir() + QStringLiteral("/session.json"))).at(1).toObject(),
             before.at(1).toObject());

    QVERIFY(SessionManager::instance().restore());
    const QList<DocumentTab *> tabs = SessionManager::instance().windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 3);
    SessionManager::instance().windows().at(0)->setCurrentTabIndex(1);
    QCOMPARE(cursorLine(tabs.at(1)), 1);
    QCOMPARE(tabs.at(1)->viewMode(), Mode::Visual);
    QVERIFY(tabs.at(1)->isVisualLocked());
    QVERIFY(tabs.at(1)->languageOverridden());
    SessionManager::instance().windows().at(0)->setCurrentTabIndex(2);
    QCOMPARE(cursorLine(tabs.at(2)), 2);
    QCOMPARE(tabs.at(2)->viewMode(), Mode::Source);
}

// A View Only tab comes back in Scroll or columns, with the count and width,
// as it was left: Preferences > Read mode > Start in is for new tabs.
void TestSession::viewOnlyTabComesBackAsItWasLeft()
{
    Settings::instance().setValue(key::restoreSession, true);
    const auto restore = qScopeGuard([] { Settings::instance().reset(key::readStart); });
    const QString a = write("a.md", "# a\n\ntext\n");
    const QString b = write("b.md", "# b\n\ntext\n");
    const QString c = write("c.md", "# c\n\ntext\n");
    Settings::instance().setValue(key::readStart, QStringLiteral("scroll"));
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    QVERIFY(w->openFile(c));
    DocumentTab *columns = w->tabs().at(0);
    columns->setViewMode(Mode::Visual);
    columns->setVisualLocked(true);
    columns->setReadColumns(2);
    columns->setReadChars(60);
    columns->setColumns(true);
    DocumentTab *scroll = w->tabs().at(1);
    scroll->setViewMode(Mode::Visual);
    scroll->setVisualLocked(true);
    scroll->setReadColumns(3);
    scroll->setReadChars(90);
    QVERIFY(!scroll->wantsColumns());
    w->tabs().at(2)->setViewMode(Mode::Visual); // Not locked: for writing.
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    // Whatever Start in says now, each tab is as it was left.
    for (const bool startInColumns : {false, true}) {
        Settings::instance().setValue(key::readStart, startInColumns ? QStringLiteral("columns") : QStringLiteral("scroll"));
        QVERIFY(SessionManager::instance().restore());
        MainWindow *restored = SessionManager::instance().windows().at(0);
        const QList<DocumentTab *> tabs = restored->tabs();
        QCOMPARE(tabs.size(), 3);
        for (int i : {2, 1, 0}) // (A tab not shown yet is read, and set up, when it is.)
            restored->setCurrentTabIndex(i);
        QVERIFY(tabs.at(0)->isVisualLocked());
        QVERIFY(tabs.at(0)->wantsColumns());
        QCOMPARE(tabs.at(0)->readColumns(), 2);
        QCOMPARE(tabs.at(0)->readChars(), 60);
        QVERIFY(tabs.at(1)->isVisualLocked());
        QVERIFY(!tabs.at(1)->wantsColumns());
        QCOMPARE(tabs.at(1)->readColumns(), 3);
        QCOMPARE(tabs.at(1)->readChars(), 90);
        QVERIFY(!tabs.at(2)->isVisualLocked());
        QVERIFY(!tabs.at(2)->wantsColumns());
        QVERIFY(SessionManager::instance().quit());
        closeWindows();
    }
}

// So does every other tab, a source one and one for writing too, with what
// typing past the last column does there; and the reading layout the user
// named, with its own count and width.
void TestSession::everyTabComesBackInItsColumns()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.md", "# a\n\ntext\n");
    const QString b = write("b.txt", "plain\n");
    const QString c = write("c.md", "# c\n\ntext\n");
    const QString d = write("d.md", "# d\n\ntext\n");
    MainWindow *w = makeWindow();
    w->resize(1400, 800);
    for (const QString &path : {a, b, c, d})
        QVERIFY(w->openFile(path));
    DocumentTab *visual = w->tabs().at(0);
    visual->setViewMode(Mode::Visual);
    visual->setReadColumns(2);
    visual->setReadChars(60);
    visual->setColumns(true);
    visual->setCaretMove(md::CaretMove::Page);
    DocumentTab *source = w->tabs().at(1);
    source->setReadColumns(3);
    source->setReadChars(45);
    source->setColumns(true);
    source->setCaretMove(md::CaretMove::Lines);
    // Beside the source there are none; the wish is kept.
    DocumentTab *both = w->tabs().at(2);
    both->setViewMode(Mode::SourceVisual);
    both->setReadColumns(2);
    both->setColumns(true);
    DocumentTab *named = w->tabs().at(3);
    named->setViewMode(Mode::Visual);
    named->setReadColumns(2);
    named->setReadChars(55);
    named->setColumns(true);
    QTRY_COMPARE(named->columnsShownCount(), 2); // (What is on screen is what is kept.)
    QVERIFY(named->saveLayoutAs(QStringLiteral("Train")));
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    const QList<DocumentTab *> tabs = restored->tabs();
    QCOMPARE(tabs.size(), 4);
    for (int i : {3, 2, 1, 0}) // (A tab not shown yet is read, and set up, when it is.)
        restored->setCurrentTabIndex(i);
    QVERIFY(!tabs.at(0)->isVisualLocked());
    QVERIFY(tabs.at(0)->isReadMode());
    QCOMPARE(tabs.at(0)->readColumns(), 2);
    QCOMPARE(tabs.at(0)->readChars(), 60);
    QCOMPARE(tabs.at(0)->caretMove(), md::CaretMove::Page);
    QVERIFY(tabs.at(1)->showsColumns());
    QCOMPARE(tabs.at(1)->readColumns(), 3);
    QCOMPARE(tabs.at(1)->readChars(), 45);
    QCOMPARE(tabs.at(1)->caretMove(), md::CaretMove::Lines);
    QVERIFY(tabs.at(2)->wantsColumns() && !tabs.at(2)->showsColumns());
    QCOMPARE(tabs.at(2)->readColumns(), 2);
    QCOMPARE(tabs.at(2)->caretMove(), md::CaretMove::Column);
    QVERIFY(tabs.at(3)->isReadMode());
    QCOMPARE(tabs.at(3)->layoutName(), QStringLiteral("Train"));
    QCOMPARE(tabs.at(3)->readColumns(), 2);
    QCOMPARE(tabs.at(3)->readChars(), 55);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    // The named layout is gone when the session is read: the columns stay.
    QVERIFY(QDir(d + QStringLiteral(".layout")).removeRecursively());
    QVERIFY(SessionManager::instance().restore());
    DocumentTab *tab = SessionManager::instance().windows().at(0)->tabs().at(3);
    SessionManager::instance().windows().at(0)->setCurrentTabIndex(3);
    QVERIFY(tab->layoutName().isEmpty());
    QVERIFY(tab->wantsColumns());
    QCOMPARE(tab->readColumns(), 2);
    QCOMPARE(tab->readChars(), 55);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
}

// A tab for writing in a session from before (and one with values from a
// newer or a broken file) starts as a new one does.
void TestSession::tabsOfAnOldSessionStartInScroll()
{
    Settings::instance().setValue(key::restoreSession, true);
    const auto restore = qScopeGuard([] { Settings::instance().reset(key::readStart); });
    Settings::instance().setValue(key::readStart, QStringLiteral("columns")); // (For View Only.)
    const QString a = write("a.md", "# a\n\ntext\n");
    const QString b = write("b.md", "# b\n\ntext\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    for (DocumentTab *tab : w->tabs()) {
        tab->setViewMode(Mode::Visual);
        tab->setVisualLocked(false);
        tab->setReadColumns(2);
        tab->setColumns(true);
        tab->setCaretMove(md::CaretMove::Page);
    }
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    const QString file = SessionManager::dataDir() + QStringLiteral("/session.json");
    QJsonObject root = QJsonDocument::fromJson(read(file)).object();
    QJsonArray windows = root.value(QStringLiteral("windows")).toArray();
    QJsonObject window = windows.at(0).toObject();
    QJsonArray tabs = window.value(QStringLiteral("tabs")).toArray();
    QJsonObject old = tabs.at(0).toObject();
    for (const char *name : {"readLayout", "readColumns", "readChars", "caretMove"}) {
        QVERIFY2(old.contains(QLatin1String(name)), name); // (Saved now.)
        old.remove(QLatin1String(name));
    }
    tabs[0] = old;
    QJsonObject odd = tabs.at(1).toObject();
    odd[QStringLiteral("readColumns")] = -5;
    odd[QStringLiteral("readChars")] = QStringLiteral("many");
    odd[QStringLiteral("caretMove")] = QStringLiteral("sideways");
    odd[QStringLiteral("readLayoutName")] = 7;
    tabs[1] = odd;
    window[QStringLiteral("tabs")] = tabs;
    windows[0] = window;
    root[QStringLiteral("windows")] = windows;
    QFile out(file);
    QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
    out.write(QJsonDocument(root).toJson());
    out.close();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    for (int i : {1, 0})
        restored->setCurrentTabIndex(i);
    DocumentTab *tab = restored->tabs().at(0);
    QCOMPARE(tab->viewMode(), Mode::Visual);
    QVERIFY(!tab->wantsColumns());
    QCOMPARE(tab->caretMove(), md::CaretMove::Column);
    tab = restored->tabs().at(1);
    QVERIFY(tab->wantsColumns());
    QVERIFY(tab->readColumns() >= 0);
    QVERIFY(tab->readChars() >= 40);
    QCOMPARE(tab->caretMove(), md::CaretMove::Column);
    QVERIFY(tab->layoutName().isEmpty());
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
}

// A session saved before tabs kept their layout has none: its View Only tabs
// start as new ones do (Start in), with the preferences' count and width.
void TestSession::viewOnlyTabOfAnOldSessionStartsAsANewOne()
{
    Settings::instance().setValue(key::restoreSession, true);
    const auto restore = qScopeGuard([] {
        Settings::instance().reset(key::readStart);
        Settings::instance().reset(key::readColumns);
    });
    const QString a = write("a.md", "# a\n\ntext\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    w->tabs().at(0)->setViewMode(Mode::Visual);
    w->tabs().at(0)->setVisualLocked(true);
    w->tabs().at(0)->setReadColumns(2);
    w->tabs().at(0)->setColumns(false);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    // The file as an older version wrote it: no layout fields.
    const QString file = SessionManager::dataDir() + QStringLiteral("/session.json");
    QJsonObject root = QJsonDocument::fromJson(read(file)).object();
    QJsonArray windows = root.value(QStringLiteral("windows")).toArray();
    QJsonObject window = windows.at(0).toObject();
    QJsonArray tabs = window.value(QStringLiteral("tabs")).toArray();
    QJsonObject entry = tabs.at(0).toObject();
    QVERIFY(entry.contains(QStringLiteral("readLayout"))); // (Saved now.)
    QCOMPARE(entry.value(QStringLiteral("mode")).toString(), QStringLiteral("view"));
    for (const char *name : {"readLayout", "readColumns", "readChars"})
        entry.remove(QLatin1String(name));
    tabs[0] = entry;
    window[QStringLiteral("tabs")] = tabs;
    windows[0] = window;
    root[QStringLiteral("windows")] = windows;
    QFile out(file);
    QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
    out.write(QJsonDocument(root).toJson());
    out.close();

    for (const bool startInColumns : {false, true}) {
        Settings::instance().setValue(key::readStart, startInColumns ? QStringLiteral("columns") : QStringLiteral("scroll"));
        Settings::instance().setValue(key::readColumns, 4);
        QVERIFY(SessionManager::instance().restore());
        DocumentTab *tab = SessionManager::instance().windows().at(0)->tabs().at(0);
        QVERIFY(tab->isVisualLocked());
        QCOMPARE(tab->wantsColumns(), startInColumns);
        QCOMPARE(tab->readColumns(), 4);
        QVERIFY(SessionManager::instance().quit());
        closeWindows();
        // (The quit saved the new form: put the old one back for the next round.)
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(QJsonDocument(root).toJson());
        out.close();
    }
}

// A plain-text tab that an older version saved as View Only does not start
// in columns: "Start in" is for Markdown, as for a newly opened tab.
void TestSession::plainTextTabOfAnOldSessionIgnoresStartIn()
{
    Settings::instance().setValue(key::restoreSession, true);
    const auto restore = qScopeGuard([] { Settings::instance().reset(key::readStart); });
    const QString b = write("b.txt", "plain text\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(b));
    QVERIFY(!w->tabs().at(0)->isMarkdown());
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    // As an older version could write it: View Only, no layout fields.
    const QString file = SessionManager::dataDir() + QStringLiteral("/session.json");
    QJsonObject root = QJsonDocument::fromJson(read(file)).object();
    QJsonArray windows = root.value(QStringLiteral("windows")).toArray();
    QJsonObject window = windows.at(0).toObject();
    QJsonArray tabs = window.value(QStringLiteral("tabs")).toArray();
    QJsonObject entry = tabs.at(0).toObject();
    entry[QStringLiteral("mode")] = QStringLiteral("view");
    for (const char *name : {"readLayout", "readColumns", "readChars"})
        entry.remove(QLatin1String(name));
    tabs[0] = entry;
    window[QStringLiteral("tabs")] = tabs;
    windows[0] = window;
    root[QStringLiteral("windows")] = windows;
    QFile out(file);
    QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
    out.write(QJsonDocument(root).toJson());
    out.close();

    Settings::instance().setValue(key::readStart, QStringLiteral("columns"));
    QVERIFY(SessionManager::instance().restore());
    DocumentTab *tab = SessionManager::instance().windows().at(0)->tabs().at(0);
    QVERIFY(!tab->isMarkdown());
    QVERIFY(!tab->wantsColumns());
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
}

// Switching a View Only tab between Scroll and columns, or its count or
// width, is written by the next backup round as other tab changes are, so a
// crash does not lose it.
void TestSession::viewOnlyLayoutChangeIsBackedUp()
{
    Settings::instance().setValue(key::restoreSession, true);
    const auto restore = qScopeGuard([] { Settings::instance().reset(key::readStart); });
    Settings::instance().setValue(key::readStart, QStringLiteral("scroll"));
    const QString a = write("layout.md", "# a\n\ntext\n");
    MainWindow *w = makeWindow();
    w->resize(1400, 800);
    QVERIFY(w->openFile(a));
    QVERIFY(QTest::qWaitForWindowExposed(w));
    DocumentTab *tab = w->tabs().at(0);
    tab->setViewMode(Mode::Visual);
    tab->setVisualLocked(true);
    SessionManager::instance().saveSession();
    const auto stored = [](const char *name) {
        return QJsonDocument::fromJson(read(SessionManager::dataDir() + QStringLiteral("/session.json")))
            .object()
            .value(QStringLiteral("windows"))
            .toArray()
            .at(0)
            .toObject()
            .value(QStringLiteral("tabs"))
            .toArray()
            .at(0)
            .toObject()
            .value(QLatin1String(name));
    };
    QCOMPARE(stored("readLayout").toString(), QStringLiteral("scroll"));

    tab->setColumns(true);
    QTRY_COMPARE_WITH_TIMEOUT(stored("readLayout").toString(), QStringLiteral("columns"), 8000);
    QTRY_VERIFY(tab->isReadMode());
    // The count and the width, as the popup's buttons and slider set them.
    const int count = tab->columnsShownCount() > 1 ? 1 : 2;
    tab->setReadColumns(count);
    QTRY_COMPARE_WITH_TIMEOUT(stored("readColumns").toInt(), count, 8000);
    tab->setCaretMove(md::CaretMove::Page);
    QTRY_VERIFY_WITH_TIMEOUT(!stored("caretMove").toString().isEmpty() && stored("caretMove").toString() != QStringLiteral("column"), 8000);
    const int chars = tab->readChars() == 60 ? 70 : 60;
    tab->setReadChars(chars);
    QTRY_COMPARE_WITH_TIMEOUT(stored("readChars").toInt(), chars, 8000);
    tab->setColumns(false);
    QTRY_COMPARE_WITH_TIMEOUT(stored("readLayout").toString(), QStringLiteral("scroll"), 8000);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
}

// Whatever needs the text of a tab not shown yet reads it first: the text,
// saving, a change of line ending (which marks it modified and backs it up).
void TestSession::needingATabsTextReadsIt()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.txt", "a\n");
    const QString b = write("b.txt", "bee\r\nsea\r\n");
    const QString c = write("c.txt", "see\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    QVERIFY(w->openFile(c));
    w->setCurrentTabIndex(0);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    const QList<DocumentTab *> tabs = restored->tabs();
    QVERIFY(tabs.at(1)->isDeferred() && tabs.at(2)->isDeferred());
    QCOMPARE(tabs.at(1)->text(), QStringLiteral("bee\nsea\n"));
    QVERIFY(!tabs.at(1)->file()->isDeferred());
    QVERIFY(tabs.at(2)->file()->isDeferred());
    // Changing a tab's line ending reads it first, so the file keeps what it has.
    tabs.at(2)->setLineEnding(DocumentTab::LineEnding::CRLF);
    QVERIFY(tabs.at(2)->isModified());
    QCOMPARE(tabs.at(2)->text(), QStringLiteral("see\n"));
    QCOMPARE(m_prompts, 0);
    // Saved from the session's side: the deferred tab of an unchanged file
    // is no work to lose, the changed one is backed up.
    QVERIFY(SessionManager::instance().saveSession().isEmpty());
    QCOMPARE(backupCount(), 1);
    QCOMPARE(read(c), QByteArray("see\n"));
    QVERIFY(tabs.at(2)->save(c));
    QCOMPARE(read(c), QByteArray("see\r\n"));
}

// Tabs dragged to another window, moved or copied, are read when they show;
// a copy has the state the session stored.
void TestSession::deferredTabsMoveAndCopy()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.md", "one\ntwo\n");
    const QString b = write("b.md", "# b\n\nx\ny\nz\n");
    const QString c = write("c.txt", "see\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    QVERIFY(w->openFile(c));
    w->tabs().at(1)->setViewMode(Mode::SourceVisual);
    w->tabs().at(1)->goToLine(4);
    w->setCurrentTabIndex(0);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    const QList<DocumentTab *> tabs = restored->tabs();
    QVERIFY(tabs.at(1)->isDeferred() && tabs.at(2)->isDeferred());
    // Copy to New Window: a second tab with the first's state and text.
    MainWindow *copyWindow = restored->moveTabsToNewWindow({tabs.at(1)}, std::nullopt, false, true);
    m_made.append(copyWindow);
    QCOMPARE(restored->tabs().size(), 3);
    QCOMPARE(copyWindow->tabs().size(), 1);
    DocumentTab *copy = copyWindow->tabs().at(0);
    QCOMPARE(copy->path(), b);
    QCOMPARE(copy->text(), QStringLiteral("# b\n\nx\ny\nz\n"));
    QCOMPARE(copy->viewMode(), Mode::SourceVisual);
    QCOMPARE(cursorLine(copy), 3);
    // Move to New Window: the tab goes as it is and reads when shown there.
    MainWindow *moved = restored->moveTabsToNewWindow({tabs.at(2)});
    m_made.append(moved);
    QCOMPARE(moved->tabs().size(), 1);
    QCOMPARE(moved->tabs().at(0), tabs.at(2));
    QVERIFY(!tabs.at(2)->isDeferred());
    QCOMPARE(tabs.at(2)->text(), QStringLiteral("see\n"));
    QCOMPARE(m_prompts, 0);
}

// A file that went away between the restore and its tab being shown leaves
// an empty tab marked as deleted, not a crash or a prompt.
void TestSession::fileGoneBeforeItsTabIsShown()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.txt", "a\n");
    const QString b = write("b.txt", "bee\n");
    MainWindow *w = makeWindow();
    QVERIFY(w->openFile(a));
    QVERIFY(w->openFile(b));
    w->setCurrentTabIndex(0);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    QVERIFY(restored->tabs().at(1)->isDeferred());
    QVERIFY(QFile::remove(b));
    restored->setCurrentTabIndex(1);
    DocumentTab *tab = restored->tabs().at(1);
    QVERIFY(!tab->isDeferred());
    QVERIFY(tab->document()->isEmpty());
    QVERIFY(tab->file()->isOrphaned());
    QVERIFY(!tab->isModified());
    QCOMPARE(m_prompts, 0);
}

void TestSession::quitPrompts()
{
    const QString f = write("f.txt", "a\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(f));
    append(window->tabs().at(0), QStringLiteral("edit"));
    window->newFile();
    append(window->tabs().at(1), QStringLiteral("scratch"));
    window->newFile(); // Empty untitled never prompts.
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(2), 5000);

    QVERIFY(SessionManager::instance().quit());
    QCOMPARE(m_prompts, 2);
    QCOMPARE(read(f), QByteArray("a\n"));
    QCOMPARE(backupCount(), 0);
    closeWindows();
    // Discarded on purpose: the next start opens a new file instead.
    QVERIFY(!SessionManager::instance().restore());
}

void TestSession::recoveryOff()
{
    Settings::instance().setValue(key::restoreUnsaved, false);
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("scratch"));
    QTest::qWait(2500);
    QCOMPARE(backupCount(), 0);
    closeWindows();
    QVERIFY(!SessionManager::instance().restore());
}

void TestSession::recentFiles()
{
    Settings &settings = Settings::instance();
    settings.clearRecentFiles();
    const QString a = write("a.txt", "a\n");
    const QString b = write("b.txt", "b\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(a));
    QCOMPARE(settings.recentFiles(), QStringList{a});

    settings.setValue(key::rememberRecent, false);
    QVERIFY(settings.recentFiles().isEmpty());
    QVERIFY(window->openFile(b));
    QVERIFY(settings.recentFiles().isEmpty());

    settings.setValue(key::rememberRecent, true);
    const QString c = write("c.txt", "c\n");
    QVERIFY(window->openFile(c));
    QCOMPARE(settings.recentFiles(), QStringList{c});
}

void TestSession::welcomeFollowsRecentFiles()
{
    Settings &settings = Settings::instance();
    settings.clearRecentFiles();
    MainWindow *window = makeWindow(); // No tabs: the welcome page shows.
    // The page is built when the event loop first finds the group empty.
    WelcomeView *welcome = nullptr;
    QTRY_VERIFY((welcome = window->findChild<WelcomeView *>()) && welcome->isVisible());
    auto headings = [welcome] {
        int count = 0;
        for (QLabel *label : welcome->findChildren<QLabel *>(QStringLiteral("WelcomeHeading")))
            count += label->text() == QLatin1String("Recent");
        return count;
    };
    QCOMPARE(headings(), 0);
    settings.addRecentFile(write("a.txt", "a\n"));
    QTRY_COMPARE(headings(), 1);
    settings.clearRecentFiles(); // File > Open Recent > Clear Recently Opened.
    QTRY_COMPARE(headings(), 0);
}

void TestSession::encodingNameIsRestored()
{
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("日本語"));
    window->tabs().at(0)->setEncoding(QStringLiteral("Shift_JIS"));
    window->newFile();
    append(window->tabs().at(1), QStringLiteral("abc"));
    window->tabs().at(1)->setEncoding(encoding::utf8Bom);

    SessionManager::instance().saveSession();
    closeWindows();
    QVERIFY(SessionManager::instance().restore());
    const QList<DocumentTab *> tabs = SessionManager::instance().windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 2);
    QCOMPARE(tabs.at(0)->encoding(), QStringLiteral("Shift_JIS"));
    QCOMPARE(tabs.at(0)->text(), QStringLiteral("日本語"));
    QCOMPARE(tabs.at(1)->encoding(), encoding::utf8Bom);
    SessionManager::instance().saveSession();
}

void TestSession::indentationIsRestored()
{
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("a\n  b\n  c\n"));
    window->tabs().at(0)->setIndentation({3, false}); // chosen by the user
    window->newFile();
    append(window->tabs().at(1), QStringLiteral("a\n\tb\n\tc\n")); // detected, not saved as an override

    SessionManager::instance().saveSession();
    closeWindows();
    QVERIFY(SessionManager::instance().restore());
    const QList<DocumentTab *> tabs = SessionManager::instance().windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 2);
    QVERIFY(tabs.at(0)->indentationOverridden());
    QCOMPARE(tabs.at(0)->indentation(), (indentation::Settings{3, false}));
    // Content arrives with the restore, so a tab without an override detects.
    QVERIFY(!tabs.at(1)->indentationOverridden());
    QCOMPARE(tabs.at(1)->indentation().insertSpaces, false);
    SessionManager::instance().saveSession();
}

void TestSession::missingFileIsSkipped()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString gone = write("gone.txt", "x\n");
    const QString kept = write("kept.txt", "y\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(gone));
    QVERIFY(window->openFile(kept));
    QVERIFY(SessionManager::instance().quit());
    closeWindows();
    QVERIFY(QFile::remove(gone));

    QVERIFY(SessionManager::instance().restore());
    const QList<DocumentTab *> tabs = SessionManager::instance().windows().at(0)->tabs();
    QCOMPARE(tabs.size(), 1);
    QCOMPARE(tabs.at(0)->path(), kept);
}

// Big files of a session load off the GUI thread: restore() returns with
// the small ones, and each big one's tab comes once it has loaded, in its
// place (group, order, current tab) with its mode, language, caret and
// scroll position. The session meanwhile keeps them where they were.
void TestSession::bigFilesRestoreInTheBackground()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString a = write("a.md", "# a\n");
    const QString big1 = write("big1.md", bigText("first"));
    const QString c = write("c.txt", "c\n");
    const QString big2 = write("big2.txt", bigText("second"));
    const QString d = write("d.txt", "d\n");

    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(a));
    QVERIFY(window->openFile(big1));
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 2, 10000);
    QVERIFY(window->openFile(c));
    EditorGroup *right = window->addGroup(window->mainGroup(), MainWindow::SplitDirection::Right);
    window->activateGroup(right);
    QVERIFY(window->openFile(big2));
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 4, 10000);
    QVERIFY(window->openFile(d));
    DocumentTab *tab1 = window->mainGroup()->tab(1);
    QCOMPARE(tab1->path(), big1);
    window->mainGroup()->setCurrentIndex(1);
    tab1->setViewMode(Mode::Source);
    tab1->setLanguage(QStringLiteral("Python"));
    tab1->goToLine(3000);
    const int top1 = tab1->sourceView()->topLine();
    QVERIFY(top1 > 0);
    right->setCurrentIndex(0); // big2
    window->mainGroup()->setCurrentIndex(0);
    window->activateGroup(window->mainGroup());
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    const QList<MainWindow *> windows = SessionManager::instance().windows();
    QCOMPARE(windows.size(), 1);
    MainWindow *restored = windows.at(0);
    // The small files are there at once, the big ones are loading.
    QCOMPARE(restored->groups().size(), 2);
    QCOMPARE(pathsOf(restored->groups().at(0)), (QStringList{a, c}));
    QCOMPARE(pathsOf(restored->groups().at(1)), (QStringList{d}));
    QVERIFY(TextFile::isLoadingPath(big1));
    QVERIFY(TextFile::isLoadingPath(big2));
    // restore() wrote the session again: with the loading tabs in place.
    QCOMPARE(storedGroups(), (QList<QStringList>{{a, big1, c}, {big2, d}}));

    QTRY_COMPARE_WITH_TIMEOUT(restored->tabCount(), 5, 10000);
    QCOMPARE(pathsOf(restored->groups().at(0)), (QStringList{a, big1, c}));
    QCOMPARE(pathsOf(restored->groups().at(1)), (QStringList{big2, d}));
    // Current tabs as they were.
    QCOMPARE(restored->groups().at(0)->currentTab()->path(), a);
    QCOMPARE(restored->groups().at(1)->currentTab()->path(), big2);
    DocumentTab *back1 = restored->groups().at(0)->tab(1);
    QCOMPARE(back1->viewMode(), Mode::Source);
    QVERIFY(back1->languageOverridden());
    QCOMPARE(back1->definitionName(), QStringLiteral("Python"));
    QCOMPARE(cursorLine(back1), 2999);
    QVERIFY(!back1->isModified());
    QCOMPARE(back1->text().toUtf8(), read(big1));
    QTRY_COMPARE(back1->sourceView()->topLine(), top1);
    QCOMPARE(restored->groups().at(1)->tab(0)->text().toUtf8(), read(big2));
}

// A session written while its big files are still loading has them, so a
// crash (or quit) then loses no tab; they come back on the next start.
void TestSession::crashWhileRestoringKeepsTheSession()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString small = write("small.txt", "small\n");
    const QString big = write("big.md", bigText("big"));
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(big));
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 1, 10000);
    QVERIFY(window->openFile(small));
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    for (int round = 0; round < 2; ++round) {
        QVERIFY(SessionManager::instance().restore());
        QCOMPARE(SessionManager::instance().windows().at(0)->tabCount(), 1);
        QVERIFY(TextFile::isLoadingPath(big));
        // Saved while loading; then a crash: no close events, the load stops.
        SessionManager::instance().saveSession();
        closeWindows();
        QVERIFY(!TextFile::isLoadingPath(big));
        QCOMPARE(storedGroups(), (QList<QStringList>{{big, small}}));
        QCOMPARE(read(big), bigText("big")); // Never written to.
    }
    QVERIFY(SessionManager::instance().restore());
    MainWindow *restored = SessionManager::instance().windows().at(0);
    QTRY_COMPARE_WITH_TIMEOUT(restored->tabCount(), 2, 10000);
    QCOMPARE(pathsOf(restored->mainGroup()), (QStringList{big, small}));
    QCOMPARE(restored->tabs().at(0)->text().toUtf8(), bigText("big"));
}

// A file changed on disk while it loads for the restore ends up with what
// is on disk now.
void TestSession::fileChangedWhileRestoringIsReloaded()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString big = write("changing.md", bigText("before"));
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(big));
    QTRY_COMPARE_WITH_TIMEOUT(window->tabCount(), 1, 10000);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    QVERIFY(TextFile::isLoadingPath(big));
    const QByteArray after = bigText("after, longer");
    QCOMPARE(write("changing.md", after), big);
    MainWindow *restored = SessionManager::instance().windows().at(0);
    QTRY_COMPARE_WITH_TIMEOUT(restored->tabCount(), 1, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(restored->tabs().at(0)->text().toUtf8(), after, 10000);
    QVERIFY(!restored->tabs().at(0)->isModified());
}

// Closing a window whose big files still load stops their loads, but not one
// another window restores too; that window gets its tab.
void TestSession::closingAWindowWhileRestoring()
{
    Settings::instance().setValue(key::restoreSession, true);
    const QString shared = write("shared.md", bigText("shared"));
    const QString own = write("own.md", bigText("own"));
    MainWindow *first = makeWindow();
    QVERIFY(first->openFile(shared));
    QVERIFY(first->openFile(own));
    QTRY_COMPARE_WITH_TIMEOUT(first->tabCount(), 2, 10000);
    MainWindow *second = makeWindow();
    QVERIFY(second->openFile(shared));
    QCOMPARE(second->tabCount(), 1);
    QVERIFY(SessionManager::instance().quit());
    closeWindows();

    QVERIFY(SessionManager::instance().restore());
    const QList<MainWindow *> windows = SessionManager::instance().windows();
    QCOMPARE(windows.size(), 2);
    QVERIFY(windows.at(0)->isOpening());
    delete windows.at(0);
    QVERIFY(!TextFile::isLoadingPath(own));
    QVERIFY(TextFile::isLoadingPath(shared));
    MainWindow *left = SessionManager::instance().windows().at(0);
    QTRY_COMPARE_WITH_TIMEOUT(left->tabCount(), 1, 10000);
    QCOMPARE(left->tabs().at(0)->path(), shared);
    QCOMPARE(left->tabs().at(0)->text().toUtf8(), bigText("shared"));
    QTest::qWait(50); // The stopped load reports nothing.
    QCOMPARE(left->tabCount(), 1);
}

void TestSession::autoSaveWhileSaving()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    Settings::instance().setValue(key::autoSave, QStringLiteral("onFocusChange"));
    const QByteArray base = bigText("focus");
    const QString path = write("focus.txt", base);
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(path));
    QTRY_VERIFY(!window->isOpening());
    DocumentTab *tab = window->currentTab();
    append(tab, QStringLiteral("first"));
    SaveGate gate;
    QVERIFY(tab->file()->saveInBackground(tab));
    QVERIFY(gate.entered());
    QEvent deactivate(QEvent::WindowDeactivate);
    QApplication::sendEvent(window, &deactivate);
    gate.release();
    QTRY_VERIFY(!tab->file()->isSaving());
    QCOMPARE(gate.calls(), 1);
    QCOMPARE(read(path), base + "first");

    append(tab, QStringLiteral("second"));
    QVERIFY(tab->file()->saveInBackground(tab));
    append(tab, QStringLiteral("third"));
    QApplication::sendEvent(window, &deactivate);
    QTRY_VERIFY(!tab->file()->isSaving());
    QCOMPARE(gate.calls(), 3);
    QCOMPARE(read(path), base + "firstsecondthird");
    QVERIFY(!tab->isModified());
    QCOMPARE(m_prompts, 0);
}

void TestSession::autoSaveConflict()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    Settings::instance().setValue(key::autoSave, QStringLiteral("onFocusChange"));
    const QString path = write("conflict.txt", bigText("original"));
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(path));
    QTRY_VERIFY(!window->isOpening());
    DocumentTab *tab = window->currentTab();
    append(tab, QStringLiteral("mine"));
    SaveGate gate;
    QEvent deactivate(QEvent::WindowDeactivate);
    QApplication::sendEvent(window, &deactivate);
    QVERIFY(gate.entered());
    QCOMPARE(write("conflict.txt", "foreign"), path);
    gate.release();
    QTRY_VERIFY(!tab->file()->isSaving());
    QVERIFY(tab->isModified());
    QVERIFY(tab->file()->hasSaveConflict());
    QVERIFY(window->statusBar()->currentMessage().contains(QStringLiteral("Auto save skipped")));
    QCOMPARE(read(path), QByteArray("foreign"));
    QCOMPARE(m_prompts, 0);
}

void TestSession::backupDuringSave()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    const QByteArray base = bigText("backup");
    const QString path = write("backup.txt", base);
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(path));
    QTRY_VERIFY(!window->isOpening());
    DocumentTab *tab = window->currentTab();
    m_entered = false;
    m_gate.acquire(m_gate.available());
    SessionManager::setBackupHook([this] {
        m_entered = true;
        m_gate.acquire();
    });
    append(tab, QStringLiteral("first"));
    SaveGate gate;
    QVERIFY(tab->file()->saveInBackground(tab));
    QVERIFY(gate.entered());
    QTRY_VERIFY_WITH_TIMEOUT(m_entered.load(), 10000);
    append(tab, QStringLiteral("second"));
    gate.release();
    QTRY_VERIFY(!tab->file()->isSaving());
    QVERIFY(tab->isModified());
    QCOMPARE(read(path), base + "first");
    SessionManager::setBackupHook({});
    m_gate.release();
    QTRY_COMPARE_WITH_TIMEOUT(tab->file()->backupSerial(), tab->file()->changeSerial(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(1), 5000);
    const QString backup = SessionManager::dataDir() + QStringLiteral("/backups/") + storedBackup();
    QCOMPARE(read(backup), base + "firstsecond");
    QVERIFY(tab->file()->saveInBackground(tab));
    QTRY_VERIFY(!tab->file()->isSaving());
    QTRY_VERIFY_WITH_TIMEOUT(backupsWritten(0), 5000);
    QCOMPARE(read(path), base + "firstsecond");
}

void TestSession::quitDuringSave_data()
{
    QTest::addColumn<bool>("lastWindow");
    QTest::newRow("quit") << false;
    QTest::newRow("close-window") << true;
}

void TestSession::quitDuringSave()
{
    TextFile::setSaveThresholdForTests(testSaveThreshold);
    QFETCH(bool, lastWindow);
    const QByteArray base = bigText("quit");
    const QString path = write("quit.txt", base);
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(path));
    QTRY_VERIFY(!window->isOpening());
    DocumentTab *tab = window->currentTab();
    append(tab, QStringLiteral("first"));
    SaveGate gate;
    QVERIFY(tab->file()->saveInBackground(tab));
    QVERIFY(gate.entered());
    append(tab, QStringLiteral("second"));
    QVERIFY(tab->file()->saveInBackground(tab));
    gate.release();
    QVERIFY(lastWindow ? window->close() : SessionManager::instance().quit());
    QCOMPARE(gate.calls(), 2);
    QCOMPARE(m_prompts, 0);
    QCOMPARE(read(path), base + "firstsecond");
    QCOMPARE(backupCount(), 0);
}

void TestSession::autoSaveAfterDelay()
{
    Settings::instance().setValue(key::autoSave, QStringLiteral("afterDelay"));
    const QString f = write("f.txt", "x\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(f));
    append(window->tabs().at(0), QStringLiteral("Y"));
    QCOMPARE(read(f), QByteArray("x\n"));
    QTRY_COMPARE_WITH_TIMEOUT(read(f), QByteArray("x\nY"), 4000);
    QVERIFY(!window->tabs().at(0)->isModified());

    window->newFile();
    append(window->tabs().at(1), QStringLiteral("untitled"));
    QTest::qWait(1500);
    QVERIFY(window->tabs().at(1)->isModified());

    // Changing the setting applies to edits already waiting.
    Settings::instance().setValue(key::autoSave, QStringLiteral("off"));
    append(window->tabs().at(0), QStringLiteral("Z"));
    QTest::qWait(1500);
    QCOMPARE(read(f), QByteArray("x\nY"));
    Settings::instance().setValue(key::autoSave, QStringLiteral("afterDelay"));
    QTRY_COMPARE_WITH_TIMEOUT(read(f), QByteArray("x\nYZ"), 4000);
}

void TestSession::autoSaveOnFocusChange()
{
    Settings::instance().setValue(key::autoSave, QStringLiteral("onFocusChange"));
    const QString a = write("a.txt", "a\n");
    const QString b = write("b.txt", "b\n");
    MainWindow *window = makeWindow();
    QVERIFY(window->openFile(a));
    QVERIFY(window->openFile(b));
    window->setCurrentTabIndex(0);
    append(window->tabs().at(0), QStringLiteral("1"));
    QCOMPARE(read(a), QByteArray("a\n"));
    window->setCurrentTabIndex(1);
    QCOMPARE(read(a), QByteArray("a\n1"));

    append(window->tabs().at(1), QStringLiteral("2"));
    QCOMPARE(read(b), QByteArray("b\n"));
    QEvent deactivate(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(window, &deactivate);
    QCOMPARE(read(b), QByteArray("b\n2"));
    QCOMPARE(m_prompts, 0);
}

void TestSession::recoveryDataIsPrivate()
{
#ifndef Q_OS_UNIX
    QSKIP("Unix modes; elsewhere the per-user folder's ACL applies");
#else
    const auto mode = [](const QString &path) {
        struct stat info {};
        return ::stat(QFile::encodeName(path).constData(), &info) == 0 ? int(info.st_mode & 07777) : -1;
    };
    const QString data = SessionManager::dataDir();
    const QString backups = data + QStringLiteral("/backups");
    // A data folder left world-readable by an older version or a umask.
    QVERIFY(QDir().mkpath(backups));
    QVERIFY(::chmod(QFile::encodeName(data).constData(), 0755) == 0);
    QVERIFY(::chmod(QFile::encodeName(backups).constData(), 0777) == 0);
    const mode_t oldMask = ::umask(0); // Files would be 0666 by default.

    auto &session = SessionManager::instance();
    MainWindow *window = makeWindow();
    window->newFile();
    DocumentTab *tab = window->tabs().at(0);
    append(tab, QStringLiteral("secret"));
    const bool saved = session.saveSession().isEmpty();
    ::umask(oldMask);
    QVERIFY(saved);
    const QString backup = backups + u'/' + tab->file()->backupName();
    QCOMPARE(read(backup), QByteArray("secret"));
    QCOMPARE(mode(data), 0700);
    QCOMPARE(mode(backups), 0700);
    QCOMPARE(mode(backup), 0600);
    QCOMPARE(mode(data + QStringLiteral("/session.json")), 0600);

    // Created afresh: private from the start.
    closeWindows();
    QVERIFY(QDir(data).removeRecursively());
    window = makeWindow();
    window->newFile();
    tab = window->tabs().at(0);
    append(tab, QStringLiteral("again"));
    QVERIFY(session.saveSession().isEmpty());
    QCOMPARE(mode(data), 0700);
    QCOMPARE(mode(backups), 0700);
    QCOMPARE(mode(backups + u'/' + tab->file()->backupName()), 0600);
#endif
}

#ifdef Q_OS_UNIX
void TestSession::sigtermBacksUp()
{
    MainWindow *window = makeWindow();
    window->newFile();
    append(window->tabs().at(0), QStringLiteral("typed just now"));
    QCOMPARE(backupCount(), 0); // Faster than the backup timer.

    QVERIFY(::raise(SIGTERM) == 0);
    QTRY_VERIFY_WITH_TIMEOUT(SessionManager::instance().windows().isEmpty(), 2000);
    QCOMPARE(m_prompts, 0);
    QCOMPARE(backupCount(), 1);
}
#endif

QTEST_MAIN(TestSession)
#include "test_session.moc"
