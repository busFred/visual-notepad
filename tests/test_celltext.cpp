// Text typed in the box over a table's cell is in the document before it is
// saved, packed, moved or closed: nothing of it is lost, whichever way.
#include "Commands.h"
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "MainWindow.h"
#include "Session.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "markdown/VisualView.h"
#include "pack/Pack.h"
#include "print/PrintDialog.h"
#include "print/PrintLayout.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>

#ifdef Q_OS_UNIX
#include <csignal>
#endif

using namespace vn;
using Scope = MainWindow::CloseScope;

namespace {

const QByteArray before = "| Name | State |\n| ----- | ----- |\n| Linux | done |\n\nText.\n";

QByteArray bytesOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class TestCellText : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void closing_data();
    void closing();
    void closingOneOfTwoViews_data();
    void closingOneOfTwoViews();
    void closingSavedTabsKeepsIt();
    void nothingTyped_data();
    void nothingTyped();
    void saving_data();
    void saving();
    void savingUnderAnotherName();
    void autoSaveAfterDelay();
    void autoSaveOnFocusChange();
    void escapeAfterASave();
    void spacesAndBarsWhileSaving();
    void packing();
    void printing();
    void moving_data();
    void moving();
#ifdef Q_OS_UNIX
    // Last: the session stays in its quitting state afterwards.
    void endedBySystem();
#endif

private:
    MainWindow *makeWindow();
    QPlainTextEdit *box() const;
    // Opens the file, the box over its first cell, and types.
    void open(MainWindow *window, const QString &typed);
    static void trigger(MainWindow *window, const QString &name);
    static bool has(const QString &text, const QString &typed) { return text.contains(typed) && text.contains(u"Linux"); }

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_path;
    QPointer<DocumentTab> m_tab;
    QList<QPointer<MainWindow>> m_made;
    // Answers what is asked: a box with this button, a file dialog with this path.
    QTimer m_answers;
    QMessageBox::StandardButton m_answer = QMessageBox::Cancel;
    QString m_target;
    int m_asked = 0;
};

void TestCellText::initTestCase()
{
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
    SessionManager::instance().start();
    connect(&m_answers, &QTimer::timeout, this, [this] {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal || !modal->isVisible())
            return;
        if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
            dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"))->setText(m_target);
            QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
            return;
        }
        ++m_asked;
        auto *box = qobject_cast<QMessageBox *>(modal);
        if (box && box->button(m_answer))
            box->button(m_answer)->click();
        else
            modal->close();
    });
    m_answers.start(20);
}

void TestCellText::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_path = m_dir->filePath(QStringLiteral("table.md"));
    QFile file(m_path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(before), before.size());
    file.close();
    m_asked = 0;
    m_answer = QMessageBox::Cancel;
    m_target.clear();
    Settings::instance().useFile(m_dir->filePath(QStringLiteral("settings.ini")));
    SessionManager::setDataDir(m_dir->filePath(QStringLiteral("data")));
}

void TestCellText::cleanup()
{
    TextFile::setSaveThresholdForTests(0);
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    for (const QPointer<MainWindow> &window : std::as_const(m_made))
        delete window.data();
    m_made.clear();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

MainWindow *TestCellText::makeWindow()
{
    auto *window = new MainWindow;
    m_made.append(window);
    window->resize(900, 600);
    window->show();
    window->activateWindow();
    return QTest::qWaitForWindowActive(window) ? window : nullptr;
}

QPlainTextEdit *TestCellText::box() const
{
    const auto boxes = m_tab->visualView()->viewport()->findChildren<QPlainTextEdit *>(QStringLiteral("TableCellEditor"));
    for (QPlainTextEdit *box : boxes) {
        if (box->isVisibleTo(m_tab->visualView()))
            return box;
    }
    return nullptr;
}

void TestCellText::open(MainWindow *window, const QString &typed)
{
    QVERIFY(window);
    QVERIFY(window->openFile(m_path));
    m_tab = window->currentTab();
    QVERIFY(m_tab);
    m_tab->setVisualLocked(false);
    m_tab->setViewMode(DocumentTab::ViewMode::Visual);
    VisualView *view = m_tab->visualView();
    view->setFocus();
    m_tab->grab();
    for (int y = 10; y < 200 && !box(); y += 8)
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, QPoint(60, y));
    QVERIFY(box());
    QVERIFY(box()->hasFocus());
    QTest::keyClicks(box(), typed);
    // It is only in the box so far.
    QVERIFY(!m_tab->isModified());
    QCOMPARE(m_tab->text().toUtf8(), before);
}

void TestCellText::trigger(MainWindow *window, const QString &name)
{
    const QList<QAction *> actions = window->findChildren<QAction *>();
    for (QAction *action : actions) {
        if (action->text() == command(name)->menuText)
            return action->trigger();
    }
    QFAIL("no such command");
}

// ---------------------------------------------------------------------------
// Closing

void TestCellText::closing_data()
{
    QTest::addColumn<QString>("what");
    QTest::addColumn<int>("answer");
    for (const char *what : {"tab", "all tabs", "last window", "one of two windows", "quit"}) {
        QTest::addRow("%s, save", what) << QString::fromLatin1(what) << int(QMessageBox::Save);
        QTest::addRow("%s, don't save", what) << QString::fromLatin1(what) << int(QMessageBox::Discard);
        QTest::addRow("%s, cancel", what) << QString::fromLatin1(what) << int(QMessageBox::Cancel);
    }
}

void TestCellText::closing()
{
    QFETCH(QString, what);
    QFETCH(int, answer);
    m_answer = QMessageBox::StandardButton(answer);
    if (what == QLatin1String("one of two windows"))
        QVERIFY(makeWindow());
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;

    const bool goes = m_answer != QMessageBox::Cancel;
    if (what == QLatin1String("tab"))
        QCOMPARE(window->closeTabs(window->currentTabIndex(), Scope::This), goes);
    else if (what == QLatin1String("all tabs"))
        QCOMPARE(window->closeTabs(window->currentTabIndex(), Scope::All), goes);
    else if (what == QLatin1String("quit"))
        QCOMPARE(SessionManager::instance().quit(), goes);
    else
        QCOMPARE(window->close(), goes);

    QCOMPARE(m_asked, 1);
    if (m_answer == QMessageBox::Save)
        QVERIFY(has(QString::fromUtf8(bytesOf(m_path)), QStringLiteral(" more")));
    else
        QCOMPARE(bytesOf(m_path), before);
    if (!goes) {
        QVERIFY(m_tab);
        QVERIFY(m_tab->isModified());
        QVERIFY(has(m_tab->text(), QStringLiteral(" more")));
    }
}

void TestCellText::closingOneOfTwoViews_data()
{
    QTest::addColumn<bool>("all");
    QTest::newRow("the tab") << false;
    QTest::newRow("the window") << true;
}

void TestCellText::closingOneOfTwoViews()
{
    // Another window goes on showing the file: nothing is asked, and it has
    // the text.
    QFETCH(bool, all);
    MainWindow *other = makeWindow();
    QVERIFY(other);
    QVERIFY(other->openFile(m_path));
    DocumentTab *stays = other->currentTab();
    MainWindow *window = other->moveTabsToNewWindow({stays}, std::nullopt, false, true);
    QVERIFY(window);
    m_made.append(window);
    window->resize(900, 600);
    window->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(window));
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    QVERIFY(m_tab != stays);
    QVERIFY(all ? window->close() : window->closeTabs(window->currentTabIndex(), Scope::This));
    QCOMPARE(m_asked, 0);
    QVERIFY(has(stays->text(), QStringLiteral(" more")));
    QVERIFY(stays->isModified());
}

void TestCellText::closingSavedTabsKeepsIt()
{
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    QVERIFY(window->closeTabs(window->currentTabIndex(), Scope::Saved));
    QCOMPARE(m_asked, 0);
    QCOMPARE(window->currentTab(), m_tab.data());
    QVERIFY(m_tab->isModified());
    QVERIFY(has(m_tab->text(), QStringLiteral(" more")));
}

void TestCellText::nothingTyped_data()
{
    QTest::addColumn<QString>("what");
    for (const char *what : {"tab", "saved tabs", "window", "quit", "auto save", "move", "save", "typed and taken back"})
        QTest::newRow(what) << QString::fromLatin1(what);
}

void TestCellText::nothingTyped()
{
    QFETCH(QString, what);
    MainWindow *window = makeWindow();
    open(window, {});
    if (QTest::currentTestFailed())
        return;
    const std::shared_ptr<TextFile> file = TextFile::find(m_path);
    QVERIFY(file);
    const quint64 serial = file->changeSerial();
    if (what == QLatin1String("typed and taken back")) {
        QTest::keyClicks(box(), QStringLiteral("ab"));
        QTest::keyClick(box(), Qt::Key_Backspace);
        QTest::keyClick(box(), Qt::Key_Backspace);
    }
    if (what == QLatin1String("saved tabs")) {
        QVERIFY(window->closeTabs(window->currentTabIndex(), Scope::Saved));
    } else if (what == QLatin1String("window")) {
        QVERIFY(window->close());
    } else if (what == QLatin1String("quit")) {
        QVERIFY(SessionManager::instance().quit());
    } else if (what == QLatin1String("auto save")) {
        Settings::instance().setValue(key::autoSave, QStringLiteral("onFocusChange"));
        QEvent deactivate(QEvent::WindowDeactivate);
        QCoreApplication::sendEvent(window, &deactivate);
    } else if (what == QLatin1String("move")) {
        m_made.append(window->moveTabsToNewWindow({m_tab}));
    } else if (what == QLatin1String("save")) {
        trigger(window, QStringLiteral("file.save"));
    } else {
        QVERIFY(window->closeTabs(window->currentTabIndex(), Scope::This));
    }
    QCOMPARE(m_asked, 0);
    QCOMPARE(file->changeSerial(), serial);
    QVERIFY(!file->isModified());
    QCOMPARE(bytesOf(m_path), before);
}

// ---------------------------------------------------------------------------
// Saving

void TestCellText::saving_data()
{
    QTest::addColumn<bool>("background");
    QTest::newRow("at once") << false;
    QTest::newRow("in the background") << true;
}

void TestCellText::saving()
{
    QFETCH(bool, background);
    if (background)
        TextFile::setSaveThresholdForTests(1);
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    trigger(window, QStringLiteral("file.save"));
    QTRY_VERIFY_WITH_TIMEOUT(!m_tab->file()->isSaving(), 10000);
    QVERIFY(has(QString::fromUtf8(bytesOf(m_path)), QStringLiteral(" more")));
    QVERIFY(!m_tab->isModified());
    // The box stays, and what is typed on goes in as well.
    QCoreApplication::processEvents();
    QVERIFY(box());
    QTest::keyClicks(box(), QStringLiteral(" still"));
    QTest::keyClick(box(), Qt::Key_Return);
    QVERIFY(has(m_tab->text(), QStringLiteral(" more still")));
    QVERIFY(m_tab->isModified());
}

void TestCellText::savingUnderAnotherName()
{
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    m_target = m_dir->filePath(QStringLiteral("copy.md"));
    trigger(window, QStringLiteral("file.saveAs"));
    QVERIFY(has(QString::fromUtf8(bytesOf(m_target)), QStringLiteral(" more")));
    QCOMPARE(bytesOf(m_path), before);
}

void TestCellText::autoSaveAfterDelay()
{
    Settings::instance().setValue(key::autoSave, QStringLiteral("afterDelay"));
    MainWindow *window = makeWindow();
    // Typing in the box alone brings the save.
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    QTRY_VERIFY_WITH_TIMEOUT(has(QString::fromUtf8(bytesOf(m_path)), QStringLiteral(" more")), 10000);
    QCoreApplication::processEvents();
    QVERIFY(box());
    QVERIFY(box()->hasFocus());
    QTest::keyClicks(box(), QStringLiteral(" still"));
    QTRY_VERIFY_WITH_TIMEOUT(has(QString::fromUtf8(bytesOf(m_path)), QStringLiteral(" more still")), 10000);
}

void TestCellText::autoSaveOnFocusChange()
{
    Settings::instance().setValue(key::autoSave, QStringLiteral("onFocusChange"));
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    QEvent deactivate(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(window, &deactivate);
    QVERIFY(has(QString::fromUtf8(bytesOf(m_path)), QStringLiteral(" more")));
}

void TestCellText::escapeAfterASave()
{
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    trigger(window, QStringLiteral("file.save"));
    QVERIFY(m_tab->text().contains(QStringLiteral(" more")));
    QTest::keyClick(box(), Qt::Key_Escape);
    QVERIFY(!box());
    QVERIFY(!m_tab->text().contains(QStringLiteral(" more")));
    QVERIFY(m_tab->isModified());
}

void TestCellText::spacesAndBarsWhileSaving()
{
    MainWindow *window = makeWindow();
    // The document has these in another form than the box.
    open(window, QStringLiteral(" a|b "));
    if (QTest::currentTestFailed())
        return;
    trigger(window, QStringLiteral("file.save"));
    QCoreApplication::processEvents();
    QVERIFY(box());
    QVERIFY(box()->toPlainText().endsWith(QStringLiteral(" a|b ")));
    const QString once = m_tab->text();
    trigger(window, QStringLiteral("file.save"));
    QCOMPARE(m_tab->text(), once);
    QTest::keyClicks(box(), QStringLiteral("c"));
    QTest::keyClick(box(), Qt::Key_Return);
    QVERIFY(m_tab->text().contains(QStringLiteral(" a\\|b c")));
}

// ---------------------------------------------------------------------------
// Taking it elsewhere

void TestCellText::packing()
{
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    m_target = m_dir->filePath(QStringLiteral("table.textpack"));
    trigger(window, QStringLiteral("file.pack"));
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    QString error;
    const std::shared_ptr<Pack> pack = Pack::unpack(bytesOf(m_target), &error);
    QVERIFY2(pack, qPrintable(error));
    QVERIFY(has(QString::fromUtf8(bytesOf(pack->textPath())), QStringLiteral(" more")));
    // Packing is no saving.
    QVERIFY(m_tab->isModified());
    QCOMPARE(bytesOf(m_path), before);
}

void TestCellText::printing()
{
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    m_answers.stop();
    const auto resume = qScopeGuard([this] { m_answers.start(20); });
    const auto printed = [window] {
        trigger(window, QStringLiteral("file.print"));
        const std::unique_ptr<print::PrintDialog> dialog(window->findChild<print::PrintDialog *>());
        QImage page(600, 800, QImage::Format_RGB32);
        page.fill(Qt::white);
        if (dialog) {
            QPainter painter(&page);
            dialog->source().paintPage(painter, 0);
        }
        return page;
    };
    const QImage first = printed();
    // The box has ended by now at the latest.
    QVERIFY(has(m_tab->text(), QStringLiteral(" more")));
    QCOMPARE(printed(), first);
    m_tab->document()->undo();
    QVERIFY(!m_tab->text().contains(QStringLiteral(" more")));
    QVERIFY(printed() != first);
}

void TestCellText::moving_data()
{
    QTest::addColumn<bool>("window");
    QTest::newRow("to a new window") << true;
    QTest::newRow("to a group beside") << false;
}

void TestCellText::moving()
{
    QFETCH(bool, window);
    MainWindow *from = makeWindow();
    QVERIFY(from);
    from->newFile(); // (Stays behind.)
    open(from, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    if (window) {
        MainWindow *to = from->moveTabsToNewWindow({m_tab});
        QVERIFY(to);
        m_made.append(to);
        QCOMPARE(m_tab->window(), to);
    } else {
        EditorGroup *group = from->groupOf(m_tab);
        from->dropTabs({m_tab}, group, -1, MainWindow::SplitDirection::Right, false);
        QVERIFY(from->groupOf(m_tab) != group);
    }
    QVERIFY(has(m_tab->text(), QStringLiteral(" more")));
    QVERIFY(m_tab->isModified());
    QCOMPARE(m_asked, 0);
}

#ifdef Q_OS_UNIX
void TestCellText::endedBySystem()
{
    MainWindow *window = makeWindow();
    open(window, QStringLiteral(" more"));
    if (QTest::currentTestFailed())
        return;
    QVERIFY(::raise(SIGTERM) == 0);
    QTRY_VERIFY_WITH_TIMEOUT(SessionManager::instance().windows().isEmpty(), 5000);
    QCOMPARE(m_asked, 0);
    QCOMPARE(bytesOf(m_path), before);
    const QDir backups(m_dir->filePath(QStringLiteral("data/backups")));
    const QStringList names = backups.entryList(QDir::Files);
    QCOMPARE(names.size(), 1);
    QVERIFY(has(QString::fromUtf8(bytesOf(backups.filePath(names.constFirst()))), QStringLiteral(" more")));
}
#endif

QTEST_MAIN(TestCellText)
#include "test_celltext.moc"
