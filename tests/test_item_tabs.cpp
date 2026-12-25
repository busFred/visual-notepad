// Pictures, diagrams, tables and equations opened on their own: a tab beside
// the document (ItemTab), not a window over the main one. Set
// VN_SCREENSHOT_DIR=<dir> to save renderings of the side tab and its menu.
#include "Commands.h"
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "ItemTab.h"
#include "MainWindow.h"
#include "Session.h"
#include "Settings.h"
#include "TextFile.h"
#include "Theme.h"
#include "editor/TextView.h"
#include "markdown/BlockRenderer.h"
#include "markdown/BlockViewer.h"
#include "markdown/ImageViewer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/RemoteImages.h"
#include "markdown/VisualView.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFrame>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QScopeGuard>
#include <QPointer>
#include <QPushButton>
#include <QSlider>
#include <QStatusBar>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>

#include <memory>

using namespace vn;

class TestItemTabs : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void clickOpensSideTabBySplitting();
    void graphvizDiagramOpensItsTab();
    void secondClickReusesTheTab();
    void opensInTheGroupOnTheRight();
    void tabMenuHasTheItemCommands();
    void showInDocumentSelectsTheItem();
    void moveToNewWindowMakesAnOrdinaryWindow();
    void splitAndDragMoveTheTab();
    void closingTheDocumentClosesItsItems();
    void documentCommandsWithAnItemTabCurrent();
    void zoomKeysZoomTheItem();
    void editsUpdateTheTabAndDeletionKeepsTheLastPicture();
    void typingBesideAPictureKeepsItsFile();
    void diagramTabRedrawsOnAWorkerAndOnlyWhenShown();
    void diagramTabWaitsForItsDrawingInSource();
    void orphanedDiagramTabLetsItsDrawingGo();
    void pictureWithANewAddressKeepsItsTab();
    void hiddenPictureTabWithANewAddressKeepsItsTab();
    void aDiagramBeingDrawnNextToAPictureDoesNotHoldItsTab();
    void hiddenWaitingTabDoesNotLookWhenSomethingArrives();
    void aLanguageChangeOrphansADiagramFilesTab();
    void sessionLeavesItemTabsOut();
    void escapeInATabDoesNotCloseIt();
    void closingTheViewerKeepsIt();
    void tableTabTakesCopyAndSelectAll();
    void copyImageOfAWideTableIsCapped();
    void screenshots();

private:
    QString write(const QString &name, const QByteArray &content);
    QString writePicture(const QString &name, const QSize &size, const QColor &color);
    // A shown window with the document at `path` in View Only.
    MainWindow *makeWindow(const QString &path);
    // A document with a picture, in a window; the picture's line is 4.
    MainWindow *pictureWindow();
    // Clicks the first picture of the tab's visual view (View Only: a plain
    // click opens it).
    static bool clickPicture(DocumentTab *tab);
    static ItemTab *onlyItem();
    static void triggerMenuItem(const QString &text, QStringList *texts = nullptr);
    static void settle();

    QTemporaryDir m_dir;
    QList<QPointer<MainWindow>> m_made;
};

void TestItemTabs::initTestCase()
{
    QVERIFY(m_dir.isValid());
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
}

void TestItemTabs::init()
{
    const QString dir = m_dir.filePath(QStringLiteral("data-") + QTest::currentTestFunction());
    QVERIFY(QDir().mkpath(dir));
    Settings::instance().useFile(dir + QStringLiteral("/settings.ini"));
    SessionManager::setDataDir(dir + QStringLiteral("/data"));
    // A click opens a tab here (test_figure_lightbox has the floating view
    // clicks open by default).
    Settings::instance().setValue(key::figureClick, QStringLiteral("tab"));
}

void TestItemTabs::cleanup()
{
    for (const QPointer<MainWindow> &window : std::as_const(m_made))
        delete window.data();
    m_made.clear();
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    settle();
    // Item windows go with their documents.
    QVERIFY(ItemTab::all().isEmpty());
    QVERIFY(TextFile::all().isEmpty());
}

QString TestItemTabs::write(const QString &name, const QByteArray &content)
{
    const QString path = m_dir.filePath(QTest::currentTestFunction() + QStringLiteral("-") + name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return path;
}

QString TestItemTabs::writePicture(const QString &name, const QSize &size, const QColor &color)
{
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    const QString path = m_dir.filePath(name);
    return image.save(path) ? path : QString();
}

MainWindow *TestItemTabs::makeWindow(const QString &path)
{
    auto *window = new MainWindow;
    m_made.append(window);
    window->resize(1400, 860);
    window->openFile(path);
    if (DocumentTab *tab = window->currentTab()) {
        tab->setVisualLocked(true);
        tab->setViewMode(DocumentTab::ViewMode::Visual);
    }
    window->show();
    if (!QTest::qWaitForWindowExposed(window))
        qWarning("window not exposed");
    settle();
    return window;
}

MainWindow *TestItemTabs::pictureWindow()
{
    writePicture(QStringLiteral("red.png"), QSize(400, 300), Qt::red);
    writePicture(QStringLiteral("blue.png"), QSize(200, 500), Qt::blue);
    const QString path = m_dir.filePath(QStringLiteral("notes-") + QTest::currentTestFunction() + QStringLiteral(".md"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return nullptr;
    file.write("# Notes\n\nSome text before the picture.\n\n![A red square](red.png)\n\nSome text after it.\n");
    file.close();
    return makeWindow(path);
}

bool TestItemTabs::clickPicture(DocumentTab *tab)
{
    VisualView *view = tab->visualView();
    if (!view)
        return false;
    QWidget *viewport = view->viewport();
    // Where the pointer turns to a pointing hand, a click shows the picture
    // (in the column, away from the fold marks in the margin).
    for (int y = 0; y < viewport->height(); y += 4) {
        for (int x = 160; x < viewport->width() - 40; x += 40) {
            QTest::mouseMove(viewport, QPoint(x, y));
            if (viewport->cursor().shape() == Qt::PointingHandCursor) {
                QTest::mouseClick(viewport, Qt::LeftButton, {}, QPoint(x, y));
                return true;
            }
        }
    }
    return false;
}

ItemTab *TestItemTabs::onlyItem()
{
    const QList<ItemTab *> items = ItemTab::all();
    return items.size() == 1 ? items.first() : nullptr;
}

void TestItemTabs::triggerMenuItem(const QString &text, QStringList *texts)
{
    QTimer::singleShot(0, qApp, [text, texts] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        QAction *found = nullptr;
        for (QAction *action : menu->actions()) {
            if (texts)
                texts->append(action->isSeparator() ? QStringLiteral("|") : action->text());
            if (action->text() == text)
                found = action;
        }
        menu->close();
        if (!text.isEmpty()) {
            QVERIFY(found);
            found->trigger();
        }
    });
}

void TestItemTabs::settle()
{
    for (int i = 0; i < 6; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTest::qWait(10);
    }
}

// No viewer is a window of its own (owned by the main window or not).
static bool noViewerWindow()
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (qobject_cast<ImageViewer *>(widget) && widget->isVisible())
            return false;
    }
    return true;
}

void TestItemTabs::clickOpensSideTabBySplitting()
{
    MainWindow *window = pictureWindow();
    QVERIFY(window);
    DocumentTab *notes = window->currentTab();
    QCOMPARE(window->groups().size(), 1);
    QVERIFY(clickPicture(notes));
    settle();
    // A group was split off to the right, with the picture's tab in it.
    QCOMPARE(window->groups().size(), 2);
    EditorGroup *side = window->groups().value(1);
    auto *item = qobject_cast<ItemTab *>(side->currentPage());
    QVERIFY(item);
    QCOMPARE(item->document(), notes);
    QCOMPARE(item->kind(), ItemRequest::Kind::Figure);
    QCOMPARE(side->tabBar()->tabText(side->currentIndex()),
             QStringLiteral("Figure – %1").arg(notes->displayName()));
    QVERIFY(side->mapTo(window, QPoint(0, 0)).x() > window->mainGroup()->mapTo(window, QPoint(0, 0)).x());
    // The viewer is in it, with its zoom strip; no window was opened.
    auto *viewer = qobject_cast<ImageViewer *>(item->viewer());
    QVERIFY(viewer);
    QVERIFY(!viewer->isWindow());
    QVERIFY(viewer->isVisible());
    QVERIFY(viewer->findChild<QSlider *>());
    QVERIFY(noViewerWindow());
    // The document keeps the focus and the status bar.
    QCOMPARE(window->activeGroup(), window->mainGroup());
    QCOMPARE(window->currentTab(), notes);
    // The tabs of the session are the documents only.
    QCOMPARE(window->tabCount(), 1);
    QCOMPARE(window->tabs(), QList<DocumentTab *>{notes});
    QCOMPARE(window->itemTabs(), QList<ItemTab *>{item});
}

void TestItemTabs::graphvizDiagramOpensItsTab()
{
    // A DOT diagram is a diagram as a Mermaid one is: its tab says so.
    MainWindow *window = makeWindow(write(QStringLiteral("graph.md"),
                                          "# Plan\n\n```dot\ndigraph {\n  Hut -> Ridge -> Summit\n}\n```\n"));
    DocumentTab *notes = window->currentTab();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    ItemTab *item = onlyItem();
    QVERIFY(item);
    QCOMPARE(item->kind(), ItemRequest::Kind::Diagram);
    QCOMPARE(item->title(), QStringLiteral("Diagram – %1").arg(notes->displayName()));
}

void TestItemTabs::secondClickReusesTheTab()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    EditorGroup *side = window->groupOfPage(item);
    // Another document comes in front of it there; a second click brings it back.
    window->activateGroup(side);
    window->newFile();
    QVERIFY(side->currentPage() != item);
    window->activateGroup(window->mainGroup());
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(ItemTab::all().size(), 1);
    QCOMPARE(side->currentPage(), item.data());
    QCOMPARE(window->groups().size(), 2);

    // In a window of its own, the click brings that window forward.
    window->moveItemToNewWindow(item);
    settle();
    QVERIFY(item->isWindow());
    item->showMinimized();
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(ItemTab::all().size(), 1);
    QVERIFY(item->isWindow());
    QVERIFY(item->isVisible());
    QVERIFY(!(item->windowState() & Qt::WindowMinimized));
    QVERIFY(window->itemTabs().isEmpty());
}

void TestItemTabs::opensInTheGroupOnTheRight()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    // A group on the right already: the item goes there, no new split.
    EditorGroup *right = window->addGroup(window->mainGroup(), MainWindow::SplitDirection::Right);
    window->activateGroup(right);
    window->newFile();
    window->activateGroup(window->mainGroup());
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(window->groups().size(), 2);
    QCOMPARE(right->count(), 2);
    QVERIFY(qobject_cast<ItemTab *>(right->currentPage()));
}

void TestItemTabs::tabMenuHasTheItemCommands()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    ItemTab *item = onlyItem();
    EditorGroup *side = window->groupOfPage(item);
    QStringList texts;
    triggerMenuItem(QString(), &texts);
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), window->mapToGlobal(QPoint(900, 60)));
    settle();
    const QStringList expected{QStringLiteral("Close"),      QStringLiteral("Close Others"),
                               QStringLiteral("Close to the Right"), QStringLiteral("Close All"),
                               QStringLiteral("|"),          QStringLiteral("Show in Document"),
                               QStringLiteral("Copy Image"), QStringLiteral("|"),
                               QStringLiteral("Split Up"),   QStringLiteral("Split Down"),
                               QStringLiteral("Split Left"), QStringLiteral("Split Right"),
                               QStringLiteral("|"),          QStringLiteral("Move to New Window")};
    QCOMPARE(texts, expected);

    // Copy Image: the picture, at its size.
    QGuiApplication::clipboard()->clear();
    triggerMenuItem(QStringLiteral("Copy Image"));
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), window->mapToGlobal(QPoint(900, 60)));
    settle();
    QCOMPARE(QGuiApplication::clipboard()->image().size(), QSize(400, 300));

    // Close: the tab goes, and its group with it.
    triggerMenuItem(QStringLiteral("Close"));
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), window->mapToGlobal(QPoint(900, 60)));
    settle();
    QVERIFY(ItemTab::all().isEmpty());
    QCOMPARE(window->groups().size(), 1);
    QCOMPARE(window->tabCount(), 1);
}

void TestItemTabs::showInDocumentSelectsTheItem()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    ItemTab *item = onlyItem();
    EditorGroup *side = window->groupOfPage(item);
    // The document moves on meanwhile.
    QTextCursor start(notes->document());
    notes->editor()->setTextCursor(start);
    window->activateGroup(side);
    QVERIFY(!window->currentTab());

    triggerMenuItem(QStringLiteral("Show in Document"));
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), window->mapToGlobal(QPoint(900, 60)));
    settle();
    QCOMPARE(window->activeGroup(), window->mainGroup());
    QCOMPARE(window->currentTab(), notes);
    // The picture's line, selected.
    const QTextCursor cursor = notes->editor()->textCursor();
    QVERIFY(cursor.hasSelection());
    QCOMPARE(notes->document()->findBlock(cursor.selectionStart()).blockNumber(), 4);
    QCOMPARE(cursor.selectedText(), QStringLiteral("![A red square](red.png)"));
}

void TestItemTabs::moveToNewWindowMakesAnOrdinaryWindow()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<ItemTab> item = onlyItem();
    EditorGroup *side = window->groupOfPage(item);
    triggerMenuItem(QStringLiteral("Move to New Window"));
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), window->mapToGlobal(QPoint(900, 60)));
    settle();
    QVERIFY(item);
    // Not owned by the main window: it can go behind it and be minimized.
    QVERIFY(item->isWindow());
    QVERIFY(item->isVisible());
    QCOMPARE(item->parentWidget(), nullptr);
    QCOMPARE(item->windowType(), Qt::Window);
    QVERIFY(item->windowType() != Qt::Tool && item->windowType() != Qt::Dialog);
    QVERIFY(item->windowFlags() & Qt::WindowMinimizeButtonHint);
    QVERIFY(item->windowFlags() & Qt::WindowMaximizeButtonHint);
    QCOMPARE(item->windowTitle(), QStringLiteral("Figure – %1").arg(window->currentTab()->displayName()));
    QVERIFY(qobject_cast<ImageViewer *>(item->viewer())->isVisible());
    // The side group it left is gone; the document's window has no item tab.
    QCOMPARE(window->groups().size(), 1);
    QVERIFY(window->itemTabs().isEmpty());
    // Escape closes such a window, as the viewer's own window did.
    QTest::keyClick(item->viewer(), Qt::Key_Escape);
    settle();
    QVERIFY(!item);
}

void TestItemTabs::splitAndDragMoveTheTab()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<ItemTab> item = onlyItem();
    EditorGroup *side = window->groupOfPage(item);
    // Split Down moves it (an item is shown once); the emptied group goes.
    triggerMenuItem(QStringLiteral("Split Down"));
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), window->mapToGlobal(QPoint(900, 60)));
    settle();
    QVERIFY(item);
    QCOMPARE(ItemTab::all().size(), 1);
    QCOMPARE(window->groups().size(), 2);
    EditorGroup *below = window->groupOfPage(item);
    QVERIFY(below && below != window->mainGroup());
    QCOMPARE(below->count(), 1);

    // Dragged onto the document's strip, it joins that group.
    EditorGroup *main = window->mainGroup();
    std::unique_ptr<QMimeData> mime(EditorGroup::mimeForPages({item.data()}));
    const QPoint strip(main->tabBar()->mapTo(main, QPoint(main->tabBar()->tabRect(0).right() + 20, 0)).x(), 10);
    QDragEnterEvent enter(QPointF(strip), Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(main, &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent dropped(QPointF(strip), Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(main, &dropped);
    QVERIFY(dropped.isAccepted());
    settle();
    QVERIFY(item);
    QCOMPARE(window->groupOfPage(item), main);
    QCOMPARE(main->count(), 2);
    QCOMPARE(window->groups().size(), 1);
    QCOMPARE(main->currentPage(), item.data());
    // Its document and the item tab share the group: the document's menu
    // is still its own, the item's has the item commands.
    QStringList texts;
    triggerMenuItem(QString(), &texts);
    Q_EMIT main->tabContextMenuRequested(0, window->mapToGlobal(QPoint(60, 60)));
    settle();
    QVERIFY(texts.contains(QStringLiteral("Copy Path")));
    QVERIFY(!texts.contains(QStringLiteral("Show in Document")));
    // Close Others from the document closes the item tab too.
    triggerMenuItem(QStringLiteral("Close Others"));
    Q_EMIT main->tabContextMenuRequested(0, window->mapToGlobal(QPoint(60, 60)));
    settle();
    QVERIFY(!item);
    QCOMPARE(main->count(), 1);
}

void TestItemTabs::closingTheDocumentClosesItsItems()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> inTab = onlyItem();
    QVERIFY(inTab);
    // Another view of the same file has an item of its own, in a window.
    DocumentTab *other = window->copyTab(notes, window->groupOfPage(inTab), -1);
    QVERIFY(other);
    other->setVisualLocked(true);
    other->setViewMode(DocumentTab::ViewMode::Visual);
    settle();
    QVERIFY(clickPicture(other));
    settle();
    QCOMPARE(ItemTab::all().size(), 2);
    QPointer<ItemTab> otherItem = ItemTab::all().last();
    QCOMPARE(otherItem->document(), other);
    window->moveItemToNewWindow(otherItem);
    settle();
    QVERIFY(otherItem->isWindow());

    // Closing the first view closes its tab, not the other view's window.
    EditorGroup *main = window->mainGroup();
    window->activateGroup(main);
    QVERIFY(window->closeTabs(main->indexOf(notes), MainWindow::CloseScope::This));
    settle();
    QVERIFY(!inTab);
    QVERIFY(otherItem);
    // Closing the other view closes its window.
    EditorGroup *its = window->groupOf(other);
    window->activateGroup(its);
    QVERIFY(window->closeTabs(its->indexOf(other), MainWindow::CloseScope::This));
    settle();
    QVERIFY(!otherItem);
    QVERIFY(ItemTab::all().isEmpty());
}

void TestItemTabs::documentCommandsWithAnItemTabCurrent()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    ItemTab *item = onlyItem();
    EditorGroup *side = window->groupOfPage(item);
    // Clicking into the item tab makes its group the active one.
    QTest::mouseClick(item->viewer(), Qt::LeftButton, {}, item->viewer()->rect().center());
    settle();
    QCOMPARE(window->activeGroup(), side);
    QCOMPARE(window->currentTab(), nullptr);
    QCOMPARE(window->windowTitle(), QStringLiteral("Figure – %1 — Visual Notepad").arg(notes->displayName()));
    // The window's action for a command.
    const auto action = [window](const char *id) -> QAction * {
        const Command *cmd = command(QLatin1String(id));
        for (QAction *a : window->actions()) {
            if (cmd && a->text() == cmd->menuText)
                return a;
        }
        return nullptr;
    };
    // Document-only commands are off; the status bar's document cells hide.
    for (const char *id : {"file.save", "file.saveAs", "file.print", "edit.find", "edit.replace", "edit.findNext",
                           "edit.goToLine", "edit.format", "view.modeSource", "view.modeVisual", "format.bold"}) {
        QVERIFY2(action(id), id);
        QVERIFY2(!action(id)->isEnabled(), id);
    }
    for (QLabel *label : window->statusBar()->findChildren<QLabel *>()) {
        if (label->text().startsWith(QLatin1String("Ln ")) || label->text() == QLatin1String("UTF-8"))
            QVERIFY(!label->isVisibleTo(window));
    }
    // The commands that act on the current tab run without harm (none that
    // opens a dialog, a menu or a window, or quits).
    const char *ids[] = {"file.save", "file.saveAs", "file.print", "edit.undo", "edit.redo", "edit.cut", "edit.copy",
                         "edit.paste", "edit.find", "edit.replace", "edit.findNext", "edit.findPrevious",
                         "edit.findNextSelection", "edit.findPreviousSelection", "edit.goToLine",
                         "edit.toggleComment", "edit.indentLines", "edit.outdentLines", "edit.trimTrailingWhitespace",
                         "edit.format", "selection.selectAll", "selection.expand", "selection.shrink",
                         "selection.addCursorAbove", "selection.addCursorBelow", "selection.addNextOccurrence",
                         "selection.selectAllOccurrences", "selection.addCursorsToLineEnds", "selection.copyLineUp",
                         "selection.moveLineDown", "selection.deleteLine", "format.bold", "format.link",
                         "table.insert", "table.rowBelow", "view.collapseAll", "view.expandAll", "view.columns",
                         "view.modeSource", "view.modeSplit", "view.modeVisual", "view.modeViewOnly",
                         "view.scrollPageDown", "view.scrollPageUp", "view.zoomIn", "view.zoomOut",
                         "view.zoomReset", "view.wordWrap", "view.wordWrap"};
    for (const char *id : ids) {
        QVERIFY2(action(id), id);
        action(id)->trigger();
    }
    settle();
    QCOMPARE(window->activeGroup(), side);
    QCOMPARE(side->currentPage(), item);
    QVERIFY(ItemTab::all().contains(item));
    QVERIFY(!notes->isModified());
    QCOMPARE(notes->viewMode(), DocumentTab::ViewMode::Visual);
    QVERIFY(notes->isVisualLocked());
    // Close Tab closes the item tab.
    action("file.closeTab")->trigger();
    settle();
    QVERIFY(ItemTab::all().isEmpty());
    QCOMPARE(window->tabCount(), 1);
}

// With an item tab current, View > Zoom In, Zoom Out and Reset Zoom (and
// their keys) zoom its viewer as its + and − do; Reset Zoom fits it again,
// as it opened.
void TestItemTabs::zoomKeysZoomTheItem()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    ItemTab *item = onlyItem();
    QVERIFY(item);
    auto *viewer = qobject_cast<ImageViewer *>(item->viewer());
    QVERIFY(viewer);
    QTest::mouseClick(viewer, Qt::LeftButton, {}, viewer->rect().center());
    settle();
    QCOMPARE(window->currentTab(), nullptr);
    const auto action = [window](const char *id) -> QAction * {
        const Command *cmd = command(QLatin1String(id));
        for (QAction *a : window->actions()) {
            if (cmd && a->text() == cmd->menuText)
                return a;
        }
        return nullptr;
    };
    const qreal fitted = viewer->scale();
    QVERIFY(action("view.zoomIn"));
    action("view.zoomIn")->trigger();
    QVERIFY(viewer->scale() > fitted * 1.2);
    action("view.zoomIn")->trigger();
    const qreal twice = viewer->scale();
    QVERIFY(twice > fitted * 1.5);
    action("view.zoomOut")->trigger();
    QVERIFY(viewer->scale() < twice * 0.9);
    QVERIFY(viewer->scale() > fitted * 1.1);
    action("view.zoomReset")->trigger();
    QCOMPARE(viewer->scale(), fitted);
    // The keys reach the actions (the viewer is not left to take them).
    const QKeySequence in = action("view.zoomIn")->shortcut();
    QVERIFY(!in.isEmpty());
    QWidget *focus = QApplication::focusWidget();
    QVERIFY(focus && item->isAncestorOf(focus));
    QTest::keySequence(focus, in);
    QVERIFY(viewer->scale() > fitted * 1.2);
    QTest::keySequence(focus, action("view.zoomReset")->shortcut());
    QCOMPARE(viewer->scale(), fitted);
    // (QTest's last Ctrl release leaves Ctrl down for later mouse events.)
    QTest::keyClick(focus, Qt::Key_Escape);
    QCOMPARE(window->tabCount(), 1);
    QVERIFY(ItemTab::all().contains(item));
}

void TestItemTabs::editsUpdateTheTabAndDeletionKeepsTheLastPicture()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QCOMPARE(item->image().size(), QSize(400, 300));
    auto *note = item->findChild<QFrame *>(QStringLiteral("ItemNote"));
    QVERIFY(note && !note->isVisible());
    QTextDocument *doc = notes->document();
    MarkdownModel *model = notes->file()->markdownModel();

    // A line above it: the tab follows the block down.
    QTextCursor top(doc);
    top.insertText(QStringLiteral("Added first line.\n\n"));
    model->flush();
    settle();
    QCOMPARE(item->lines(), std::make_pair(6, 6));
    QCOMPARE(item->image().size(), QSize(400, 300));
    // The picture's file changes in the block: the tab shows the new one.
    QTextCursor edit(doc->findBlockByNumber(6));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(QStringLiteral("![A blue bar](blue.png)"));
    model->flush();
    settle();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(200, 500));
    QVERIFY(!item->isOrphaned());
    // A second click on it finds this tab.
    QCOMPARE(ItemTab::all().size(), 1);

    // The block deleted: the last picture stays, with a note.
    QTextCursor gone(doc->findBlockByNumber(6));
    gone.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
    gone.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
    gone.removeSelectedText();
    model->flush();
    settle();
    QVERIFY(item);
    QVERIFY(item->isOrphaned());
    QVERIFY(note->isVisible());
    QCOMPARE(item->image().size(), QSize(200, 500));
}

// Each key typed in the paragraph of a picture shown in a tab refreshes the
// tab; its file, the same as before, is not read again (a large one takes a
// tenth of a second to read, on the GUI thread). A new version of it is.
void TestItemTabs::typingBesideAPictureKeepsItsFile()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(400, 300));
    QTextDocument *doc = notes->document();
    MarkdownModel *model = notes->file()->markdownModel();
    const int reads = RenderedBlock::pictureFileReads();
    for (const QString &word : {QStringLiteral(" and"), QStringLiteral(" some"), QStringLiteral(" words")}) {
        QTextCursor edit(doc->findBlockByNumber(4));
        edit.movePosition(QTextCursor::EndOfBlock);
        edit.insertText(word);
        model->flush();
        settle();
    }
    QVERIFY(item);
    QVERIFY(!item->isOrphaned());
    QCOMPARE(item->image().size(), QSize(400, 300));
    QCOMPARE(RenderedBlock::pictureFileReads(), reads);

    // The file changes: the next refresh shows the new one.
    QVERIFY(!writePicture(QStringLiteral("red.png"), QSize(240, 120), Qt::red).isEmpty());
    QTextCursor edit(doc->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock);
    edit.insertText(QStringLiteral("!"));
    model->flush();
    settle();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(240, 120));
}

// An edited diagram shown in a tab is drawn on a worker, as the view's
// diagrams are, never at once on the GUI thread: the tab keeps the last
// picture until it is in. Behind another tab nothing is drawn for it until it
// shows again.
void TestItemTabs::diagramTabRedrawsOnAWorkerAndOnlyWhenShown()
{
    MainWindow *window =
        makeWindow(write(QStringLiteral("flow.md"), "# Flow\n\n```mermaid\ngraph TD\n  Hut-->Ridge\n```\n"));
    DocumentTab *notes = window->currentTab();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    QCOMPARE(item->kind(), ItemRequest::Kind::Diagram);
    const QSize first = item->image().size();
    QVERIFY(!first.isEmpty());
    QTextDocument *doc = notes->document();
    MarkdownModel *model = notes->file()->markdownModel();
    const auto replaceLine = [doc](int line, const QString &text) {
        QTextCursor edit(doc->findBlockByNumber(line));
        edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        edit.insertText(text);
    };

    // The parse refreshes the tab at once; the new drawing is not there yet.
    replaceLine(4, QStringLiteral("  Hut-->Ridge-->Col-->Summit-->Cairn"));
    model->flush();
    QVERIFY(item);
    QCOMPARE(item->image().size(), first);
    QTRY_VERIFY_WITH_TIMEOUT(item->image().size() != first, 60000);
    QVERIFY(!item->isOrphaned());
    const QSize second = item->image().size();

    // Another tab in front of it: the edit draws nothing for it...
    EditorGroup *side = window->groupOfPage(item);
    window->activateGroup(side);
    window->newFile();
    QVERIFY(!item->isVisible());
    replaceLine(4, QStringLiteral("  Hut-->Ridge"));
    model->flush();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QCOMPARE(item->image().size(), second);
    // ...until it shows again.
    side->setCurrentIndex(side->indexOfPage(item));
    QTRY_COMPARE_WITH_TIMEOUT(item->image().size(), first, 60000);
    QVERIFY(!item->isOrphaned());
}

// Its document in Source, nothing but the tab waits for an edited diagram's
// drawing: the drawing is not called off as unwanted (blocks no one holds
// are), and the tab shows it when it is in.
void TestItemTabs::diagramTabWaitsForItsDrawingInSource()
{
    const auto restore = qScopeGuard([] { DiagramNotifier::setAbandonedRenderGraceMs(300); });
    MainWindow *window =
        makeWindow(write(QStringLiteral("flow.md"), "# Flow\n\n```mermaid\ngraph TD\n  Hut-->Ridge\n```\n"));
    DocumentTab *notes = window->currentTab();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item && item->isVisible());
    const QSize first = item->image().size();
    QVERIFY(!first.isEmpty());
    window->activateGroup(window->mainGroup());
    notes->setViewMode(DocumentTab::ViewMode::Source);
    settle();
    // (Called off at once when unwanted: no waiting on the clock.)
    DiagramNotifier::setAbandonedRenderGraceMs(0);
    const int cancels = DiagramNotifier::cancelledCount();
    QTextCursor edit(notes->document()->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(QStringLiteral("  Hut-->Ridge-->Col-->Summit-->Cairn"));
    notes->file()->markdownModel()->flush();
    QTRY_VERIFY_WITH_TIMEOUT(item->image().size() != first, 30000);
    QCOMPARE(DiagramNotifier::cancelledCount(), cancels);
}

// A diagram file made plain text, and a diagram again: the tab opened from
// its first view follows nothing any more, and says so; the diagram opens anew.
void TestItemTabs::aLanguageChangeOrphansADiagramFilesTab()
{
    MainWindow *window = makeWindow(write(QStringLiteral("flow.mmd"), "graph TD\n  Hut-->Ridge\n"));
    DocumentTab *notes = window->currentTab();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    const QPointer<ItemTab> item = onlyItem();
    QVERIFY(item && !item->isOrphaned());
    window->activateGroup(window->mainGroup());
    notes->setLanguage(QString());
    settle();
    QVERIFY(item && item->isOrphaned());
    notes->setLanguage(QStringLiteral("Mermaid"));
    settle();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(int(ItemTab::all().size()), 2);
    QVERIFY(item && item->isOrphaned());
}

// The same, but the diagram's whole text is then deleted while it is drawn:
// the tab, orphaned, no longer wants the drawing, which is called off.
void TestItemTabs::orphanedDiagramTabLetsItsDrawingGo()
{
    const auto restore = qScopeGuard([] { DiagramNotifier::setAbandonedRenderGraceMs(300); });
    MainWindow *window =
        makeWindow(write(QStringLiteral("gone.md"), "# Flow\n\n```mermaid\ngraph TD\n  Hut-->Ridge\n```\n\nAfter.\n"));
    DocumentTab *notes = window->currentTab();
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item && item->isVisible() && !item->isOrphaned());
    window->activateGroup(window->mainGroup());
    notes->setViewMode(DocumentTab::ViewMode::Source);
    settle();
    DiagramNotifier::setAbandonedRenderGraceMs(0);
    const int cancels = DiagramNotifier::cancelledCount();
    const int renders = DiagramNotifier::renderCount();
    // A heavy diagram (some 0.4 s of merman's work), which the tab waits for.
    QString code;
    for (int i = 0; i < 300; ++i)
        code += QStringLiteral("  G%1[Gone %1] -->|go %1| G%2\n").arg(i).arg(i + 1);
    QTextCursor edit(notes->document()->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(code.trimmed());
    notes->file()->markdownModel()->flush();
    // Its whole text deleted, fence and all, while it is drawn.
    QTextCursor all(notes->document()->findBlockByNumber(2));
    QVERIFY(all.block().text().startsWith(QStringLiteral("```mermaid")));
    all.setPosition(notes->document()->find(QStringLiteral("After.")).selectionStart(), QTextCursor::KeepAnchor);
    all.removeSelectedText();
    notes->file()->markdownModel()->flush();
    settle();
    QVERIFY(item);
    QVERIFY(item->isOrphaned());
    QTRY_COMPARE_WITH_TIMEOUT(DiagramNotifier::cancelledCount(), cancels + 1, 30000);
    QCOMPARE(DiagramNotifier::renderCount(), renders + 1);
}

// The picture's address changed to another picture: the tab shows that one,
// and opening it again brings this tab forward, not a second one.
void TestItemTabs::pictureWithANewAddressKeepsItsTab()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(400, 300));
    QTextCursor edit(notes->document()->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(QStringLiteral("![A blue bar](blue.png)"));
    notes->file()->markdownModel()->flush();
    settle();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(200, 500));
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(ItemTab::all().size(), 1);
    QCOMPARE(onlyItem(), item.data());
    QCOMPARE(item->image().size(), QSize(200, 500));
}

// The same while the tab is behind another one: it draws nothing then, but
// it is still the item the picture's new address names.
void TestItemTabs::hiddenPictureTabWithANewAddressKeepsItsTab()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    EditorGroup *side = window->groupOfPage(item);
    window->activateGroup(side);
    window->newFile();
    QVERIFY(!item->isVisible());
    QTextCursor edit(notes->document()->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(QStringLiteral("![A blue bar](blue.png)"));
    notes->file()->markdownModel()->flush();
    settle();
    window->activateGroup(window->mainGroup());
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(ItemTab::all().size(), 1);
    QCOMPARE(onlyItem(), item.data());
    QCOMPARE(side->currentPage(), item.data());
    QCOMPARE(item->image().size(), QSize(200, 500));
}

// A diagram still being drawn near the picture is not the picture: the tab
// shows the picture's new look at once, not when the diagram is in.
void TestItemTabs::aDiagramBeingDrawnNextToAPictureDoesNotHoldItsTab()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(400, 300));
    // Typed over the picture's line: a diagram not drawn before (unlike
    // others in this process), then the picture with a new address.
    QTextCursor edit(notes->document()->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(QStringLiteral("```mermaid\nflowchart LR\n  Pending1 --> Pending2 --> Pending3\n```\n\n"
                                   "![A blue bar](blue.png)"));
    notes->file()->markdownModel()->flush();
    // (The parse refreshed the tab at once; the worker has not answered.)
    QVERIFY(notes->visualView()->hasPendingDiagrams());
    QCOMPARE(item->image().size(), QSize(200, 500));
}

// A tab waiting for a diagram or picture to arrive looks again when one does
// (any one: the signal does not say whose), but only while it is shown; behind
// another tab it looks when shown.
void TestItemTabs::hiddenWaitingTabDoesNotLookWhenSomethingArrives()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    auto looks = std::make_shared<int>(0);
    ItemRequest request;
    request.kind = ItemRequest::Kind::Figure;
    request.firstLine = request.lastLine = 4;
    request.picture = QStringLiteral("red.png");
    request.make = [](QWidget *parent) -> QDialog * {
        QImage image(40, 30, QImage::Format_RGB32);
        image.fill(Qt::red);
        return new ImageViewer(std::vector<ImageViewer::Entry>{{image, QString(), {}, {}, {}}}, 0, parent);
    };
    // Always still being drawn.
    request.refresh = [looks](QDialog *, const QString &, int, int) {
        ++*looks;
        return ItemRefresh{ItemRefresh::Status::Pending};
    };
    ItemTab *item = window->openItem(notes, request);
    QVERIFY(item);
    settle();
    const auto touch = [notes] {
        QTextCursor edit(notes->document()->findBlockByNumber(4));
        edit.movePosition(QTextCursor::EndOfBlock);
        edit.insertText(QStringLiteral(" "));
        notes->file()->markdownModel()->flush();
    };
    // An edit of it: it looks, and waits.
    touch();
    QCOMPARE(*looks, 1);
    // Arrivals while it waits in view: it looks each time.
    Q_EMIT DiagramNotifier::instance().ready();
    QCOMPARE(*looks, 2);
    // Behind another tab: it does not.
    window->activateGroup(window->groupOfPage(item));
    window->newFile();
    QVERIFY(!item->isVisible());
    Q_EMIT DiagramNotifier::instance().ready();
    Q_EMIT RemoteImages::instance().ready();
    QCOMPARE(*looks, 2);
    // Shown again, it looks once.
    EditorGroup *side = window->groupOfPage(item);
    side->setCurrentIndex(side->indexOfPage(item));
    QCOMPARE(*looks, 3);
}

void TestItemTabs::sessionLeavesItemTabsOut()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QHash<DocumentTab *, int> ids{{notes, 0}};
    const QJsonObject grid = window->saveGrid(ids);
    // Restored, the group that only held the item tab is not made again.
    auto *restored = new MainWindow;
    m_made.append(restored);
    auto *copy = notes->openAnotherView();
    restored->restoreGrid(grid, {{0, copy}});
    QCOMPARE(restored->tabCount(), 1);
    QCOMPARE(restored->groups().size(), 1);
}

void TestItemTabs::escapeInATabDoesNotCloseIt()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<ItemTab> item = onlyItem();
    item->viewer()->setFocus();
    QTest::keyClick(item->viewer(), Qt::Key_Escape);
    settle();
    QVERIFY(item);
    QVERIFY(item->viewer()->isVisible());
    QCOMPARE(window->groupOfPage(item), window->groups().value(1));
}

// The viewer, made as a window that deletes itself when closed, belongs to
// the tab once in it: a close does not delete it under the tab.
void TestItemTabs::closingTheViewerKeepsIt()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    QPointer<QDialog> viewer = item->viewer();
    QVERIFY(viewer);
    QVERIFY(!viewer->testAttribute(Qt::WA_DeleteOnClose));
    viewer->close();
    settle();
    QVERIFY(item);
    QVERIFY(viewer);
    QCOMPARE(item->viewer(), viewer.data());
    QVERIFY(!item->image().isNull());
}

void TestItemTabs::tableTabTakesCopyAndSelectAll()
{
    const QString path = write(QStringLiteral("table.md"), "Intro.\n\n| Run | Score |\n|-----|-------|\n| one | 1 |\n");
    MainWindow *window = makeWindow(path);
    DocumentTab *notes = window->currentTab();
    MarkdownModel *model = notes->file()->markdownModel();
    const int index = model->blockAt(2);
    QVERIFY(index >= 0);
    // The table as read mode's Open shows it.
    ItemRequest request;
    request.kind = ItemRequest::Kind::Table;
    request.firstLine = 2;
    request.lastLine = 4;
    const core::Block &block = model->parsedBlock(index);
    const QString source = model->sourceText(2, 4);
    request.make = [&block, source](QWidget *parent) -> QDialog * {
        RenderContext ctx;
        ctx.font = theme::textFont();
        ctx.codeFont = theme::editorFont();
        ctx.overflow = true;
        return new BlockViewer(RenderedBlock::create(block, source, ctx), QStringLiteral("table"), parent);
    };
    ItemTab *item = window->openItem(notes, request);
    QVERIFY(item);
    settle();
    QCOMPARE(item->kind(), ItemRequest::Kind::Table);
    EditorGroup *side = window->groupOfPage(item);
    QCOMPARE(side->tabBar()->tabText(side->indexOfPage(item)), QStringLiteral("Table \u2013 %1").arg(notes->displayName()));
    // Asked for again: the same tab.
    QCOMPARE(window->openItem(notes, request), item);
    QCOMPARE(ItemTab::all().size(), 1);
    // In the tab, Select All and Copy are the table's, not the window's
    // (which would act on no document).
    window->activateWindow();
    item->setFocus();
    settle();
    QWidget *focus = QApplication::focusWidget();
    QVERIFY(focus && item->isAncestorOf(focus));
    QGuiApplication::clipboard()->clear();
    QTest::keyClick(focus, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(focus, Qt::Key_C, Qt::ControlModifier);
    QVERIFY(QGuiApplication::clipboard()->text().contains(QStringLiteral("Score")));
    // (QTest's last Ctrl release leaves Ctrl down for later mouse events.)
    QTest::keyClick(focus, Qt::Key_Escape);
    QVERIFY(item->isVisible());
    // Its picture, for Copy Image.
    QVERIFY(!item->image().isNull());
}

// Copy Image of a very wide table: at most 4096 pixels on the longer side,
// as for pictures, not the table at twice its size (gigabytes for some).
void TestItemTabs::copyImageOfAWideTableIsCapped()
{
    QByteArray header = "|";
    QByteArray rule = "|";
    QByteArray row = "|";
    for (int i = 0; i < 400; ++i) {
        header += " Heading" + QByteArray::number(i) + " |";
        rule += "---|";
        row += " value" + QByteArray::number(i) + " |";
    }
    MainWindow *window = makeWindow(write(QStringLiteral("wide.md"), "Intro.\n\n" + header + "\n" + rule + "\n" + row + "\n"));
    DocumentTab *notes = window->currentTab();
    MarkdownModel *model = notes->file()->markdownModel();
    const int index = model->blockAt(2);
    QVERIFY(index >= 0);
    const core::Block &block = model->parsedBlock(index);
    RenderContext ctx;
    ctx.font = theme::textFont();
    ctx.codeFont = theme::editorFont();
    ctx.overflow = true;
    std::unique_ptr<RenderedBlock> rendered = RenderedBlock::create(block, model->sourceText(2, 4), ctx);
    const QSizeF natural = rendered->contentSize();
    QVERIFY2(natural.width() > 4096, qPrintable(QString::number(natural.width())));
    BlockViewer viewer(std::move(rendered), QStringLiteral("table"));
    const QImage image = viewer.image();
    QVERIFY(!image.isNull());
    QVERIFY2(qMax(image.width(), image.height()) <= 4096, qPrintable(QStringLiteral("%1 x %2").arg(image.width()).arg(image.height())));
    // The longer side uses the room it has.
    QVERIFY(image.width() >= 4000);
}

void TestItemTabs::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR not set");
    const QString path = m_dir.filePath(QStringLiteral("sample.md"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("# Training a game-playing agent\n\n"
               "A short note on how the network learns from self-play. Every position is evaluated by one shared "
               "encoder that feeds two heads, and the whole thing is trained against two targets at once.\n\n"
               "## The loss\n\n"
               "The policy head is pulled towards the move probabilities found by tree search, and the value head "
               "towards the result the game actually had.\n\n"
               "```mermaid\nflowchart TD\n  S[State s] --> E[Shared encoder]\n  E --> V[Value prediction v]\n"
               "  E --> P[Policy prediction p]\n  V --> SE[Squared error]\n  P --> CE[Cross-entropy]\n"
               "  M[MCTS policy target] --> CE\n  Z[Observed return target] --> SE\n  SE --> L[Weighted total loss]\n"
               "  CE --> L\n  R[L2 parameter penalty] --> L\n```\n\n"
               "## Notes\n\n- Targets come from the latest self-play games.\n- The two losses are weighted so "
               "neither head dominates.\n");
    file.close();
    Settings::instance().setValue(key::outline, true);
    MainWindow *window = makeWindow(path);
    DocumentTab *notes = window->currentTab();
    // The diagram is drawn on a worker: wait until a click can open it.
    bool opened = false;
    for (int i = 0; i < 100 && !opened; ++i) {
        settle();
        opened = clickPicture(notes);
    }
    QVERIFY(opened);
    settle();
    ItemTab *item = onlyItem();
    QVERIFY(item);
    QCOMPARE(item->kind(), ItemRequest::Kind::Diagram);
    // The pointer off the diagram, which would show its strip.
    QTest::mouseMove(notes->visualView()->viewport(), notes->visualView()->viewport()->rect().bottomRight() - QPoint(8, 8));
    settle();
    QVERIFY(window->grab().save(QDir(dir).filePath(QStringLiteral("side-tab.png"))));
    // The tab's menu over the window, as it pops up.
    EditorGroup *side = window->groupOfPage(item);
    const QRect tab = side->tabBar()->tabRect(side->indexOfPage(item));
    QTimer::singleShot(0, qApp, [window, dir] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        settle();
        QPixmap shot = window->grab();
        QPainter painter(&shot);
        painter.drawPixmap(window->mapFromGlobal(menu->pos()), menu->grab());
        painter.end();
        QVERIFY(shot.save(QDir(dir).filePath(QStringLiteral("side-tab-menu.png"))));
        menu->close();
    });
    Q_EMIT side->tabContextMenuRequested(side->indexOfPage(item), side->tabBar()->mapToGlobal(tab.bottomLeft() + QPoint(8, 0)));
    settle();
    // Moved to a window of its own.
    window->moveItemToNewWindow(item);
    settle();
    QVERIFY(item->grab().save(QDir(dir).filePath(QStringLiteral("side-tab-window.png"))));
}

// Keep tests away from the user's settings file.
static void useTestSettings()
{
    static QTemporaryDir dir;
    vn::Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}
Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

QTEST_MAIN(TestItemTabs)
#include "test_item_tabs.moc"
