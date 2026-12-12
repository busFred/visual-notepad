// A picture, diagram, table or equation clicked in the Visual view floats
// over its window with the rest dimmed (FigureLightbox), unless the
// preference (key::figureClick) says a tab or a window. Set
// VN_SCREENSHOT_DIR=<dir> to save renderings of it in light and dark
// colours.
#include "Commands.h"
#include "DocumentTab.h"
#include "EditorGroup.h"
#include "ExternalFiles.h"
#include "FigureLightbox.h"
#include "ItemTab.h"
#include "MainWindow.h"
#include "Session.h"
#include "Settings.h"
#include "PlainText.h"
#include "TextFile.h"
#include "editor/FindBar.h"
#include "editor/TextView.h"
#include "Theme.h"
#include "markdown/BlockRenderer.h"
#include "markdown/BlockViewer.h"
#include "markdown/ImageViewer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QDropEvent>
#include <QMimeData>
#include <QImage>
#include <QKeySequence>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QToolButton>
#include <QUrl>
#include <QClipboard>
#include <QMenu>
#include <QMenuBar>
#include <QStyleHints>
#include <QWindow>

// Qt's own switch for mnemonics (Alt+letter keys from "&"), off on macOS;
// exported, but declared only for its documentation.
QT_BEGIN_NAMESPACE
Q_GUI_EXPORT void qt_set_sequence_auto_mnemonic(bool b);
QT_END_NAMESPACE

using namespace vn;

class TestFigureLightbox : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void clickFloatsTheFigure();
    void escapeClosesIt();
    void clickOutsideClosesIt();
    void doubleClickLeavesItOpen();
    void closeButtonClosesIt();
    void tabKeyStaysInIt();
    void openAsTabIsTheTabOfOld();
    void openInNewWindowMakesAWindow();
    void preferenceSaysWhereItOpens();
    void anOpenTabIsShownNotFloated();
    void itFollowsTheSource();
    void diagramFollowsItsSource();
    void tableFloatsToo();
    void closingTheDocumentClosesIt();
    void closingTheWindowWithItOpen();
    void itBelongsToTheWindowClickedIn();
    void zoomCommandsZoomIt();
    void pasteDoesNotReachTheDocumentUnderIt();
    void undoDoesNotReachTheDocumentUnderIt();
    void windowCommandsUnderItDoNothing();
    void ctrlWClosesItNotTheDocument();
    void titleFromTheDocumentIsPlainText();
    void dropsWaitTillItCloses();
    void aFileOpenedFromOutsideClosesIt();
    void buttonsWithoutMnemonicsAsOnMacOS();
    void screenshots();

private:
    QString write(const QString &name, const QByteArray &content);
    QString writePicture(const QString &name, const QSize &size, const QColor &color);
    MainWindow *makeWindow(const QString &path);
    // A document with a picture, in a window; the picture's line is 4.
    MainWindow *pictureWindow();
    MainWindow *diagramWindow(const QByteArray &diagram);
    static bool clickPicture(DocumentTab *tab);
    static ItemTab *onlyItem();
    // The window's action for command `id`.
    static QAction *actionFor(MainWindow *window, const QString &id);
    static void settle();
    static void releaseModifiers();
    // Presses one of its buttons from the keyboard: Alt and the button's
    // letter where Qt has such keys (not on macOS, where Qt makes no keys of
    // "&"), else Tab to it and Space.
    static void pressFromKeyboard(FigureLightbox *box, QAbstractButton *button, Qt::Key letter);

    QTemporaryDir m_dir;
    QList<QPointer<MainWindow>> m_made;
};

void TestFigureLightbox::initTestCase()
{
    QVERIFY(m_dir.isValid());
    theme::apply(*qApp);
    QGuiApplication::setQuitOnLastWindowClosed(false);
}

void TestFigureLightbox::init()
{
    const QString dir = m_dir.filePath(QStringLiteral("data-") + QTest::currentTestFunction());
    QVERIFY(QDir().mkpath(dir));
    Settings::instance().useFile(dir + QStringLiteral("/settings.ini"));
    SessionManager::setDataDir(dir + QStringLiteral("/data"));
    releaseModifiers();
}

void TestFigureLightbox::releaseModifiers()
{
    // QTest leaves Ctrl or Alt down after a key click with it, for the mouse
    // events after it: a key without it lets go.
    QWidget sink;
    QTest::keyClick(&sink, Qt::Key_A);
}

void TestFigureLightbox::cleanup()
{
    for (const QPointer<MainWindow> &window : std::as_const(m_made))
        delete window.data();
    m_made.clear();
    for (MainWindow *window : SessionManager::instance().windows())
        delete window;
    settle();
    QVERIFY(ItemTab::all().isEmpty());
    QVERIFY(TextFile::all().isEmpty());
    for (QWidget *widget : QApplication::allWidgets())
        QVERIFY(!qobject_cast<FigureLightbox *>(widget));
}

QString TestFigureLightbox::write(const QString &name, const QByteArray &content)
{
    const QString path = m_dir.filePath(QTest::currentTestFunction() + QStringLiteral("-") + name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        return {};
    return path;
}

QString TestFigureLightbox::writePicture(const QString &name, const QSize &size, const QColor &color)
{
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    const QString path = m_dir.filePath(name);
    return image.save(path) ? path : QString();
}

MainWindow *TestFigureLightbox::makeWindow(const QString &path)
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
    window->activateWindow();
    settle();
    return window;
}

MainWindow *TestFigureLightbox::pictureWindow()
{
    writePicture(QStringLiteral("red.png"), QSize(400, 300), Qt::red);
    writePicture(QStringLiteral("blue.png"), QSize(200, 500), Qt::blue);
    return makeWindow(write(QStringLiteral("notes.md"),
                            "# Notes\n\nSome text before the picture.\n\n![A red square](red.png)\n\nSome text after it.\n"));
}

MainWindow *TestFigureLightbox::diagramWindow(const QByteArray &diagram)
{
    MainWindow *window = makeWindow(write(QStringLiteral("diagram.md"), "# Plan\n\n" + diagram + "\nAfter.\n"));
    // Drawn on a worker: wait until a click can open it.
    if (!QTest::qWaitFor([window] { return !window->currentTab()->visualView()->hasPendingDiagrams(); }, 60000))
        qWarning("diagram not drawn");
    settle();
    return window;
}

bool TestFigureLightbox::clickPicture(DocumentTab *tab)
{
    VisualView *view = tab->visualView();
    if (!view)
        return false;
    QWidget *viewport = view->viewport();
    // Where the pointer turns to a pointing hand, a click shows the picture.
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

ItemTab *TestFigureLightbox::onlyItem()
{
    const QList<ItemTab *> items = ItemTab::all();
    return items.size() == 1 ? items.first() : nullptr;
}

QAction *TestFigureLightbox::actionFor(MainWindow *window, const QString &id)
{
    const QString text = command(id)->menuText;
    for (QAction *action : window->actions()) {
        if (action->text() == text)
            return action;
    }
    return nullptr;
}

void TestFigureLightbox::pressFromKeyboard(FigureLightbox *box, QAbstractButton *button, Qt::Key letter)
{
    if (!QKeySequence::mnemonic(button->text()).isEmpty()) {
        QTest::keyClick(QApplication::focusWidget(), letter, Qt::AltModifier);
        releaseModifiers();
        return;
    }
    for (int i = 0; i < 10 && QApplication::focusWidget() != button; ++i)
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
    QVERIFY(box->isAncestorOf(button));
    QCOMPARE(QApplication::focusWidget(), button);
    QTest::keyClick(button, Qt::Key_Space);
}

void TestFigureLightbox::settle()
{
    for (int i = 0; i < 6; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTest::qWait(10);
    }
}

void TestFigureLightbox::clickFloatsTheFigure()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QCOMPARE(Settings::instance().text(key::figureClick), QStringLiteral("float"));
    QVERIFY(clickPicture(notes));
    settle();
    FigureLightbox *box = window->lightbox();
    QVERIFY(box);
    ItemTab *item = onlyItem();
    QVERIFY(item);
    QCOMPARE(box->item(), item);
    QCOMPARE(FigureLightbox::of(item), box);
    QCOMPARE(item->document(), notes);
    QCOMPARE(item->kind(), ItemRequest::Kind::Figure);
    // No tab, no split, no window: the whole window under it, its card in
    // the middle.
    QCOMPARE(window->groups().size(), 1);
    QVERIFY(window->itemTabs().isEmpty());
    QVERIFY(!item->isWindow());
    QCOMPARE(item->window(), window);
    QVERIFY(box->isVisible());
    QCOMPARE(box->geometry(), window->rect());
    QVERIFY(qAbs(box->card()->geometry().center().x() - box->rect().center().x()) <= 1);
    QVERIFY(qAbs(box->card()->geometry().center().y() - box->rect().center().y()) <= 1);
    QVERIFY(box->card()->width() < box->width() && box->card()->height() < box->height());
    // The picture, at its size (it fits), with its zoom strip.
    auto *viewer = qobject_cast<ImageViewer *>(item->viewer());
    QVERIFY(viewer && viewer->isVisible());
    QCOMPARE(item->image().size(), QSize(400, 300));
    QCOMPARE(viewer->scale() * viewer->devicePixelRatioF(), 1.0);
    // Above the rest of the window, which a click cannot reach.
    const QPoint middle = window->rect().center();
    QVERIFY(box->isAncestorOf(window->childAt(middle)) || window->childAt(middle) == box);
    const QPoint corner(10, window->height() - 10);
    QCOMPARE(window->childAt(corner), box);
    // The buttons say what they do.
    // With their keys: Alt+T and Alt+N (no menu's) where Qt has such keys,
    // which it has not on macOS (see pressFromKeyboard).
    QCOMPARE(box->tabButton()->text(), QStringLiteral("Open as &Tab"));
    QCOMPARE(box->windowButton()->text(), QStringLiteral("Open in &New Window"));
    QVERIFY(!box->tabButton()->toolTip().isEmpty());
    QVERIFY(!box->windowButton()->toolTip().isEmpty());
    QVERIFY(box->closeButton()->toolTip().contains(QStringLiteral("Esc")));
    QCOMPARE(box->closeButton()->accessibleName(), QStringLiteral("Close"));
    // Fingers can hit them.
    QVERIFY(box->tabButton()->height() >= 32);
    QVERIFY(box->closeButton()->height() >= 32 && box->closeButton()->width() >= 32);
    // The figure has the keys.
    QTRY_VERIFY(QApplication::focusWidget() && item->isAncestorOf(QApplication::focusWidget()));
    // Its title is what the viewer calls it.
    auto *title = box->findChild<QLabel *>(QStringLiteral("LightboxTitle"));
    QVERIFY(title);
    QCOMPARE(title->toolTip(), plainToolTip(item->description(), 4096));
    // A screen reader calls the card what its tab would be called.
    QCOMPARE(box->card()->accessibleName(), item->title());
    QCOMPARE(box->card()->accessibleDescription(), item->description());
}

void TestFigureLightbox::escapeClosesIt()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(box && item);
    QTRY_VERIFY(QApplication::focusWidget() && item->isAncestorOf(QApplication::focusWidget()));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QVERIFY(!window->lightbox());
    settle();
    QVERIFY(!box);
    QVERIFY(!item);
    QVERIFY(ItemTab::all().isEmpty());
    // The document has the keys again, and is as it was.
    QCOMPARE(window->groups().size(), 1);
    QWidget *focus = QApplication::focusWidget();
    QVERIFY(focus && notes->isAncestorOf(focus));
    // A key on a button closes it too.
    QVERIFY(clickPicture(notes));
    settle();
    box = window->lightbox();
    QVERIFY(box);
    box->windowButton()->setFocus();
    QTest::keyClick(box->windowButton(), Qt::Key_Escape);
    settle();
    QVERIFY(!box);
    QVERIFY(ItemTab::all().isEmpty());
}

void TestFigureLightbox::clickOutsideClosesIt()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    QCOMPARE(box->geometry(), window->rect());
    // Clicks as they come, to the window (the floating view is over all of
    // it), once a click can no longer be the second of a double-click.
    QWindow *handle = window->windowHandle();
    QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
    // On the card, beside the title: it stays.
    QFrame *card = box->card();
    const QPoint onCard = card->geometry().topLeft() + QPoint(4, 4);
    QTest::mouseClick(handle, Qt::LeftButton, {}, onCard);
    settle();
    QVERIFY(box && box->isVisible());
    // On the figure: it stays.
    QWidget *viewer = box->item()->viewer();
    QTest::mouseClick(handle, Qt::LeftButton, {}, viewer->mapTo(window, viewer->rect().center()));
    settle();
    QVERIFY(box && box->isVisible());
    // Pressed on the card, let go outside it (a drag that overshot): it stays.
    QTest::mousePress(handle, Qt::LeftButton, {}, onCard);
    QTest::mouseRelease(handle, Qt::LeftButton, {}, QPoint(5, 5));
    settle();
    QVERIFY(box && box->isVisible());
    // Outside it, on the dimmed window: closed.
    QTest::mouseClick(handle, Qt::LeftButton, {}, QPoint(5, window->height() / 2));
    settle();
    QVERIFY(!box);
    QVERIFY(ItemTab::all().isEmpty());
}

// A double-click on a figure (its first click opens the floating view, the
// second lands on the dimmed window around it) leaves it open.
void TestFigureLightbox::doubleClickLeavesItOpen()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QWidget *viewport = notes->visualView()->viewport();
    QPoint at;
    for (int y = 0; y < viewport->height() && at.isNull(); y += 4) {
        for (int x = 160; x < viewport->width() - 40; x += 40) {
            QTest::mouseMove(viewport, QPoint(x, y));
            if (viewport->cursor().shape() == Qt::PointingHandCursor) {
                at = QPoint(x, y) + QPoint(20, 20);
                break;
            }
        }
    }
    QVERIFY(!at.isNull());
    const QPoint inWindow = viewport->mapTo(window, at);
    QTest::mouseDClick(window->windowHandle(), Qt::LeftButton, {}, inWindow);
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    QVERIFY(!box->card()->geometry().contains(inWindow));
    QCOMPARE(ItemTab::all().size(), 1);
    // A click there afterwards is one of its own: it closes.
    QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, {}, inWindow);
    settle();
    QVERIFY(!box);
}

void TestFigureLightbox::closeButtonClosesIt()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    QTest::mouseClick(box->closeButton(), Qt::LeftButton);
    settle();
    QVERIFY(!box);
    QVERIFY(ItemTab::all().isEmpty());
    QCOMPARE(window->groups().size(), 1);
}

void TestFigureLightbox::tabKeyStaysInIt()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    FigureLightbox *box = window->lightbox();
    QVERIFY(box);
    QTRY_VERIFY(QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()));
    // Round its controls, and never to the window under it.
    QSet<QWidget *> reached;
    for (int i = 0; i < 8; ++i) {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
        QWidget *focus = QApplication::focusWidget();
        QVERIFY(focus && box->isAncestorOf(focus));
        reached.insert(focus);
    }
    QVERIFY(reached.contains(box->tabButton()));
    QVERIFY(reached.contains(box->windowButton()));
    QVERIFY(reached.contains(box->closeButton()));
    for (int i = 0; i < 8; ++i) {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(box->isAncestorOf(QApplication::focusWidget()));
    }
    // Space on a focused button presses it.
    box->closeButton()->setFocus();
    QTest::keyClick(box->closeButton(), Qt::Key_Space);
    settle();
    QVERIFY(!window->lightbox());
}

void TestFigureLightbox::openAsTabIsTheTabOfOld()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(box && item);
    // Zoomed in first: it stays so.
    item->zoom(2);
    auto *viewer = qobject_cast<ImageViewer *>(item->viewer());
    const qreal scale = viewer->scale();
    QVERIFY(scale * viewer->devicePixelRatioF() > 1.4);
    // From the keyboard.
    QTRY_VERIFY(QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()));
    pressFromKeyboard(box, box->tabButton(), Qt::Key_T);
    // (A button's key presses it as a click does, a moment long.)
    QTRY_VERIFY(!box);
    settle();
    QVERIFY(!window->lightbox());
    // The same item, where the tab preference (and every click before the
    // floating view) puts it: a group split off to the right, not current.
    QVERIFY(item);
    QCOMPARE(ItemTab::all().size(), 1);
    QCOMPARE(window->groups().size(), 2);
    EditorGroup *side = window->groups().value(1);
    QCOMPARE(window->groupOfPage(item), side);
    QCOMPARE(side->currentPage(), item.data());
    QCOMPARE(side->tabBar()->tabText(side->currentIndex()), QStringLiteral("Figure – %1").arg(notes->displayName()));
    QVERIFY(side->mapTo(window, QPoint(0, 0)).x() > window->mainGroup()->mapTo(window, QPoint(0, 0)).x());
    QCOMPARE(window->itemTabs(), QList<ItemTab *>{item});
    QCOMPARE(window->activeGroup(), window->mainGroup());
    QCOMPARE(window->currentTab(), notes);
    QVERIFY(!item->isWindow());
    QVERIFY(item->isVisible() && viewer->isVisible());
    QCOMPARE(viewer->scale(), scale);
    // As a tab opened so, it closes with its tab.
    window->activateGroup(side);
    QVERIFY(window->closeTabs(side->indexOfPage(item), MainWindow::CloseScope::This));
    settle();
    QVERIFY(!item);
    QCOMPARE(window->groups().size(), 1);
}

void TestFigureLightbox::openInNewWindowMakesAWindow()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(box && item);
    item->zoom(-1);
    auto *viewer = qobject_cast<ImageViewer *>(item->viewer());
    const qreal scale = viewer->scale();
    const QSize size = item->size();
    QTest::mouseClick(box->windowButton(), Qt::LeftButton);
    settle();
    QVERIFY(!box);
    QVERIFY(item);
    // An ordinary window of its own, as Move to New Window makes: as big as
    // the figure was, zoomed as it was.
    QVERIFY(item->isWindow());
    QVERIFY(item->isVisible());
    QCOMPARE(item->parentWidget(), nullptr);
    QCOMPARE(item->windowType(), Qt::Window);
    QVERIFY(item->windowFlags() & Qt::WindowMinimizeButtonHint);
    QCOMPARE(item->windowTitle(), QStringLiteral("Figure – %1").arg(notes->displayName()));
    QCOMPARE(item->size(), size);
    QCOMPARE(viewer->scale(), scale);
    QCOMPARE(window->groups().size(), 1);
    QVERIFY(window->itemTabs().isEmpty());
    // Escape closes such a window.
    QTest::keyClick(item->viewer(), Qt::Key_Escape);
    settle();
    QVERIFY(!item);

    // View > Move to New Window does the same for a floating figure.
    window->activateWindow();
    QVERIFY(clickPicture(notes));
    settle();
    item = onlyItem();
    QVERIFY(window->lightbox() && item);
    // From the keyboard.
    QTRY_VERIFY(QApplication::focusWidget() && window->lightbox()->isAncestorOf(QApplication::focusWidget()));
    pressFromKeyboard(window->lightbox(), window->lightbox()->windowButton(), Qt::Key_N);
    QTRY_VERIFY(!window->lightbox());
    settle();
    QVERIFY(item && item->isWindow());
    item->close();
    settle();
    QVERIFY(!item);

    releaseModifiers();
    QVERIFY(clickPicture(notes));
    settle();
    item = onlyItem();
    QVERIFY(window->lightbox() && item);
    QAction *move = actionFor(window, QStringLiteral("view.moveToNewWindow"));
    QVERIFY(move);
    move->trigger();
    settle();
    QVERIFY(!window->lightbox());
    QVERIFY(item && item->isWindow());
    // The document stayed in its window.
    QCOMPARE(window->currentTab(), notes);
    QCOMPARE(window->tabCount(), 1);
}

void TestFigureLightbox::preferenceSaysWhereItOpens()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    // A tab, as before the floating view.
    Settings::instance().setValue(key::figureClick, QStringLiteral("tab"));
    QVERIFY(clickPicture(notes));
    settle();
    QVERIFY(!window->lightbox());
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    QCOMPARE(window->itemTabs(), QList<ItemTab *>{item});
    QCOMPARE(window->groups().size(), 2);
    QCOMPARE(window->activeGroup(), window->mainGroup());
    EditorGroup *side = window->groupOfPage(item);
    window->activateGroup(side);
    QVERIFY(window->closeTabs(side->indexOfPage(item), MainWindow::CloseScope::This));
    settle();
    QVERIFY(ItemTab::all().isEmpty());

    // A window of its own.
    Settings::instance().setValue(key::figureClick, QStringLiteral("window"));
    QVERIFY(clickPicture(notes));
    settle();
    QVERIFY(!window->lightbox());
    item = onlyItem();
    QVERIFY(item);
    QVERIFY(item->isWindow() && item->isVisible());
    QCOMPARE(item->parentWidget(), nullptr);
    QVERIFY(window->itemTabs().isEmpty());
    QCOMPARE(window->groups().size(), 1);
    // As big as it would like (the picture and its strip), over the window.
    QVERIFY(item->width() >= 400 && item->height() >= 300);
    QVERIFY(window->frameGeometry().contains(item->frameGeometry().center()));
    item->close();
    settle();
    QVERIFY(!item);

    // Kept in the settings file.
    Settings::instance().sync();
    const QString file = Settings::instance().fileName();
    QCOMPARE(QSettings(file, QSettings::IniFormat).value(QString::fromLatin1(key::figureClick)).toString(),
             QStringLiteral("window"));
    Settings::instance().useFile(file);
    QCOMPARE(MainWindow::itemPlace(), MainWindow::ItemPlace::Window);
    // An unknown value floats, as the default does.
    Settings::instance().setValue(key::figureClick, QStringLiteral("sideways"));
    QCOMPARE(MainWindow::itemPlace(), MainWindow::ItemPlace::Floating);
    Settings::instance().reset(key::figureClick);
    QCOMPARE(MainWindow::itemPlace(), MainWindow::ItemPlace::Floating);
    QVERIFY(clickPicture(notes));
    settle();
    QVERIFY(window->lightbox());
}

void TestFigureLightbox::anOpenTabIsShownNotFloated()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    Settings::instance().setValue(key::figureClick, QStringLiteral("tab"));
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(item);
    EditorGroup *side = window->groupOfPage(item);
    // Behind another tab of its group.
    DocumentTab *other = window->copyTab(notes, side, -1);
    QVERIFY(other);
    side->setCurrentIndex(side->indexOf(other));
    QVERIFY(side->currentPage() != item.data());
    window->activateGroup(window->mainGroup());
    settle();
    Settings::instance().setValue(key::figureClick, QStringLiteral("float"));
    QVERIFY(clickPicture(notes));
    settle();
    // Its tab is brought forward; nothing floats.
    QVERIFY(!window->lightbox());
    QCOMPARE(ItemTab::all().size(), 1);
    QCOMPARE(side->currentPage(), item.data());

    // Floating, it is found there: asked for again, it is not opened twice.
    window->activateGroup(side);
    QVERIFY(window->closeTabs(side->indexOfPage(item), MainWindow::CloseScope::This));
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    FigureLightbox *box = window->lightbox();
    QVERIFY(box);
    item = box->item();
    // (Sent straight to the view under it, which a real click cannot reach:
    // as another way of asking for the same figure.)
    QVERIFY(clickPicture(notes));
    settle();
    QCOMPARE(window->lightbox(), box);
    QCOMPARE(box->item(), item.data());
    QCOMPARE(ItemTab::all().size(), 1);
}

void TestFigureLightbox::itFollowsTheSource()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(window->lightbox() && item);
    QCOMPARE(item->image().size(), QSize(400, 300));
    QTextDocument *doc = notes->document();
    MarkdownModel *model = notes->file()->markdownModel();
    // The picture's file changed in the block: the floating view shows the
    // new one.
    QTextCursor edit(doc->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    edit.insertText(QStringLiteral("![A blue bar](blue.png)"));
    model->flush();
    settle();
    QVERIFY(item);
    QCOMPARE(item->image().size(), QSize(200, 500));
    // What it is called follows.
    QVERIFY(item->description().contains(QStringLiteral("blue")));
    QCOMPARE(window->lightbox()->card()->accessibleDescription(), item->description());
    // Deleted: it keeps the last picture, with the note.
    QTextCursor gone(doc->findBlockByNumber(4));
    gone.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
    gone.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
    gone.removeSelectedText();
    model->flush();
    settle();
    QVERIFY(item && item->isOrphaned());
    QVERIFY(window->lightbox());
    QCOMPARE(item->image().size(), QSize(200, 500));
}

void TestFigureLightbox::diagramFollowsItsSource()
{
    MainWindow *window = diagramWindow("```mermaid\nflowchart LR\n  A[Start] --> B[End]\n```\n");
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(window->lightbox() && item);
    QCOMPARE(item->kind(), ItemRequest::Kind::Diagram);
    const QSize before = item->image().size();
    QVERIFY(!before.isEmpty());
    // A third box: drawn on a worker, then shown.
    QTextCursor edit(notes->document()->findBlockByNumber(4));
    edit.movePosition(QTextCursor::EndOfBlock);
    edit.insertText(QStringLiteral(" --> C[A much longer third step]"));
    notes->file()->markdownModel()->flush();
    QTRY_VERIFY_WITH_TIMEOUT(item && item->image().width() > before.width(), 60000);
    QVERIFY(window->lightbox());
}

void TestFigureLightbox::tableFloatsToo()
{
    MainWindow *window = makeWindow(write(QStringLiteral("table.md"), "Intro.\n\n| Run | Score |\n|-----|-------|\n| one | 1 |\n"));
    DocumentTab *notes = window->currentTab();
    MarkdownModel *model = notes->file()->markdownModel();
    const int index = model->blockAt(2);
    QVERIFY(index >= 0);
    // As read mode's Open asks for it (as tables and equations are).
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
    FigureLightbox *box = window->lightbox();
    QVERIFY(box);
    QCOMPARE(box->item(), item);
    QCOMPARE(item->kind(), ItemRequest::Kind::Table);
    QVERIFY(qobject_cast<BlockViewer *>(item->viewer())->isVisible());
    // Asked for again: the same one.
    QCOMPARE(window->openItem(notes, request), item);
    QCOMPARE(ItemTab::all().size(), 1);
    // The table's keys are its own in it, as in a tab.
    QTRY_VERIFY(QApplication::focusWidget() && item->isAncestorOf(QApplication::focusWidget()));
    // Select All and Copy are the table's (the window's are not run).
    QApplication::clipboard()->clear();
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_C, Qt::ControlModifier);
    QVERIFY(QApplication::clipboard()->text().contains(QStringLiteral("Score")));
    QVERIFY(window->lightbox());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    settle();
    QVERIFY(!window->lightbox());
    QVERIFY(ItemTab::all().isEmpty());
}

void TestFigureLightbox::closingTheDocumentClosesIt()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(box && item);
    // (Closed from elsewhere: its window's commands are the floating view's
    // while it is open, see ctrlWClosesItNotTheDocument.)
    QVERIFY(window->closeTabs(window->mainGroup()->indexOf(notes), MainWindow::CloseScope::This));
    settle();
    QVERIFY(!box);
    QVERIFY(!item);
    QVERIFY(!window->lightbox());
    QVERIFY(ItemTab::all().isEmpty());
    QVERIFY(window->tabs().isEmpty());
    QVERIFY(window->isVisible());
}

void TestFigureLightbox::closingTheWindowWithItOpen()
{
    MainWindow *window = pictureWindow();
    QVERIFY(clickPicture(window->currentTab()));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QPointer<ItemTab> item = onlyItem();
    QVERIFY(box && item);
    // As the app's windows do.
    window->setAttribute(Qt::WA_DeleteOnClose);
    QPointer<MainWindow> guard = window;
    QVERIFY(window->close());
    settle();
    QVERIFY(!guard);
    QVERIFY(!item);
    QVERIFY(!box);
    // (cleanup() checks that no file or item is left.)
}

void TestFigureLightbox::itBelongsToTheWindowClickedIn()
{
    MainWindow *first = pictureWindow();
    MainWindow *second = makeWindow(write(QStringLiteral("second.md"), "# Second\n\nIts picture.\n\n![A blue bar](blue.png)\n\nAfter it.\n"));
    // (Offscreen, a click goes to the window shown first where two overlap:
    // the other one is hidden while clicking.)
    first->hide();
    QVERIFY(clickPicture(second->currentTab()));
    settle();
    first->show();
    settle();
    QVERIFY(second->lightbox());
    QVERIFY(!first->lightbox());
    QCOMPARE(second->lightbox()->window(), second);
    QCOMPARE(second->lightbox()->item()->document(), second->currentTab());
    // Each window its own.
    second->hide();
    QVERIFY(clickPicture(first->currentTab()));
    settle();
    second->show();
    settle();
    QVERIFY(first->lightbox() && second->lightbox());
    QCOMPARE(first->lightbox()->window(), first);
    QCOMPARE(first->lightbox()->item()->document(), first->currentTab());
    QCOMPARE(ItemTab::all().size(), 2);
    // Open as Tab from the second: its own window gets the tab.
    second->lightbox()->tabButton()->click();
    settle();
    QVERIFY(!second->lightbox());
    QCOMPARE(second->itemTabs().size(), 1);
    QVERIFY(first->itemTabs().isEmpty());
    QVERIFY(first->lightbox());
}

void TestFigureLightbox::zoomCommandsZoomIt()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    ItemTab *item = onlyItem();
    QVERIFY(window->lightbox() && item);
    auto *viewer = qobject_cast<ImageViewer *>(item->viewer());
    const qreal fitted = viewer->scale();
    const int zoom = notes->zoom();
    QAction *zoomIn = actionFor(window, QStringLiteral("view.zoomIn"));
    QVERIFY(zoomIn);
    zoomIn->trigger();
    settle();
    // The figure, not the document under it.
    QVERIFY(viewer->scale() > fitted);
    QCOMPARE(notes->zoom(), zoom);
}

// While it is open, the window's commands do not reach the document under
// it (as with a tab, whose group then had the commands).
void TestFigureLightbox::pasteDoesNotReachTheDocumentUnderIt()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QVERIFY(window->lightbox());
    // An editable document under it.
    notes->setVisualLocked(false);
    settle();
    QVERIFY(window->lightbox());
    QTRY_VERIFY(QApplication::focusWidget() && window->lightbox()->isAncestorOf(QApplication::focusWidget()));
    const QString before = notes->document()->toPlainText();
    QApplication::clipboard()->setText(QStringLiteral("PASTED-UNDER-OVERLAY"));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_V, Qt::ControlModifier);
    settle();
    QVERIFY(window->lightbox());
    QCOMPARE(notes->document()->toPlainText(), before);
}

void TestFigureLightbox::undoDoesNotReachTheDocumentUnderIt()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    notes->setVisualLocked(false);
    settle();
    notes->editor()->pasteTextAt(notes->document()->characterCount() - 1, QStringLiteral("typed"));
    settle();
    notes->setVisualLocked(true);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QVERIFY(window->lightbox());
    notes->setVisualLocked(false);
    settle();
    const QString before = notes->document()->toPlainText();
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Z, Qt::ControlModifier);
    settle();
    QVERIFY(window->lightbox());
    QCOMPARE(notes->document()->toPlainText(), before);
}

void TestFigureLightbox::windowCommandsUnderItDoNothing()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    notes->setVisualLocked(false);
    settle();
    // Some of the document selected.
    QTextCursor selected(notes->document()->findBlockByNumber(2));
    selected.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    notes->editor()->setTextCursor(selected);
    notes->setVisualLocked(true);
    settle();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    notes->setVisualLocked(false);
    settle();
    QTRY_VERIFY(QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()));
    const QString before = notes->document()->toPlainText();
    const auto focusInIt = [&box] { return QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()); };
    // Cut and Copy take nothing of the document.
    QApplication::clipboard()->setText(QStringLiteral("kept"));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_X, Qt::ControlModifier);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_C, Qt::ControlModifier);
    settle();
    QCOMPARE(notes->document()->toPlainText(), before);
    QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("kept"));
    // Find and Go to Line do not take the keys into the document: Escape
    // still closes it, Tab stays in it.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_F, Qt::ControlModifier);
    settle();
    QVERIFY(focusInIt());
    QVERIFY(!notes->findBar()->isVisible());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_G, Qt::ControlModifier);
    settle();
    QVERIFY(focusInIt());
    QVERIFY(!QApplication::activeModalWidget());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
    QVERIFY(focusInIt());
    // A menu cannot be opened from the keyboard either.
    QVERIFY(!window->menuBar()->isEnabled());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_F, Qt::AltModifier);
    settle();
    QVERIFY(!qobject_cast<QMenu *>(QApplication::activePopupWidget()));
    // A command of the document's run from its action: nothing.
    actionFor(window, QStringLiteral("selection.selectAll"))->trigger();
    QVERIFY(!notes->editor()->textCursor().selectedText().contains(QStringLiteral("Notes")));
    // View > Copy to New Window: the figure, as Move does (it is shown once).
    QPointer<ItemTab> item = box->item();
    actionFor(window, QStringLiteral("view.copyToNewWindow"))->trigger();
    settle();
    QVERIFY(!box);
    QVERIFY(item && item->isWindow());
    // (No new window of documents.)
    QCOMPARE(window->tabCount(), 1);
    QCOMPARE(window->tabs(), QList<DocumentTab *>{notes});
    QVERIFY(window->menuBar()->isEnabled());
    QCOMPARE(notes->document()->toPlainText(), before);
    item->close();
    settle();
}

void TestFigureLightbox::ctrlWClosesItNotTheDocument()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    QTRY_VERIFY(QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_W, Qt::ControlModifier);
    settle();
    QVERIFY(!box);
    QVERIFY(ItemTab::all().isEmpty());
    QCOMPARE(window->tabs(), QList<DocumentTab *>{notes});
    QVERIFY(window->menuBar()->isEnabled());
    // Afterwards Ctrl+W is the document's again.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_W, Qt::ControlModifier);
    settle();
    QVERIFY(window->tabs().isEmpty());
}

// Where Qt makes no keys of "&" (macOS: its own setting, off there), Alt+T
// and Alt+N do nothing, and the buttons are reached with Tab and pressed
// with Space. Run on every platform by turning that setting off here.
void TestFigureLightbox::buttonsWithoutMnemonicsAsOnMacOS()
{
    const bool had = !QKeySequence::mnemonic(QStringLiteral("&x")).isEmpty();
    qt_set_sequence_auto_mnemonic(false);
    const auto restore = qScopeGuard([had] { qt_set_sequence_auto_mnemonic(had); });
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    QVERIFY(QKeySequence::mnemonic(box->tabButton()->text()).isEmpty());
    QTRY_VERIFY(QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()));
    // Alt+T: nothing (on macOS, Option+T types a character).
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_T, Qt::AltModifier);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_N, Qt::AltModifier);
    releaseModifiers();
    QTest::qWait(300);
    QVERIFY(box && box->isVisible());
    QVERIFY(window->itemTabs().isEmpty());
    // Tab to Open as Tab, Space.
    pressFromKeyboard(box, box->tabButton(), Qt::Key_T);
    QTRY_VERIFY(!box);
    settle();
    QCOMPARE(window->itemTabs().size(), 1);
    // And to Open in New Window.
    EditorGroup *side = window->groupOfPage(window->itemTabs().first());
    window->activateGroup(side);
    QVERIFY(window->closeTabs(side->indexOfPage(window->itemTabs().first()), MainWindow::CloseScope::This));
    settle();
    window->activateWindow();
    QVERIFY(clickPicture(notes));
    settle();
    box = window->lightbox();
    QVERIFY(box);
    QPointer<ItemTab> item = box->item();
    QTRY_VERIFY(QApplication::focusWidget() && box->isAncestorOf(QApplication::focusWidget()));
    pressFromKeyboard(box, box->windowButton(), Qt::Key_N);
    QTRY_VERIFY(!box);
    QVERIFY(item && item->isWindow());
    item->close();
    settle();
}

// Its title comes from the document (a table's or an equation's heading,
// a picture's file): shown as written, never as markup, so that an <img>
// in a heading opens no picture.
void TestFigureLightbox::titleFromTheDocumentIsPlainText()
{
    const QString probe = writePicture(QStringLiteral("probe.png"), QSize(300, 300), Qt::magenta);
    const QString heading = QStringLiteral("<b>Example</b> <img src=\"%1\">").arg(QUrl::fromLocalFile(probe).toString());
    MainWindow *window = makeWindow(write(QStringLiteral("heading.md"),
                                          "# " + heading.toUtf8() + "\n\n| Run | Score |\n|-----|-------|\n| one | 1 |\n"));
    DocumentTab *notes = window->currentTab();
    MarkdownModel *model = notes->file()->markdownModel();
    const int index = model->blockAt(2);
    QVERIFY(index >= 0);
    // The table as read mode's Open asks for it: titled with the heading
    // above it, as VisualView::openWideBlock titles it.
    const QString viewerTitle = QStringLiteral("%1 — table").arg(heading);
    ItemRequest request;
    request.kind = ItemRequest::Kind::Table;
    request.firstLine = 2;
    request.lastLine = 4;
    const core::Block &block = model->parsedBlock(index);
    const QString source = model->sourceText(2, 4);
    request.make = [&block, source, viewerTitle](QWidget *parent) -> QDialog * {
        RenderContext ctx;
        ctx.font = theme::textFont();
        ctx.codeFont = theme::editorFont();
        ctx.overflow = true;
        return new BlockViewer(RenderedBlock::create(block, source, ctx), viewerTitle, parent);
    };
    ItemTab *item = window->openItem(notes, request);
    QVERIFY(item);
    settle();
    FigureLightbox *box = window->lightbox();
    QVERIFY(box);
    QCOMPARE(item->description(), viewerTitle);
    auto *title = box->findChild<QLabel *>(QStringLiteral("LightboxTitle"));
    QVERIFY(title);
    QCOMPARE(title->textFormat(), Qt::PlainText);
    // As written (cut to its width), tags and all.
    QVERIFY(title->text().startsWith(QStringLiteral("<b>Example</b> <img")));
    QCOMPARE(title->text(), title->fontMetrics().elidedText(viewerTitle, Qt::ElideRight, title->width()));
    // Its tooltip shows the text as written too.
    QCOMPARE(title->toolTip(), plainToolTip(viewerTitle, 4096));
    QVERIFY(title->toolTip().contains(QStringLiteral("&lt;img")));
    // As does a screen reader (names are plain text).
    QCOMPARE(box->card()->accessibleDescription(), viewerTitle);
}

// Files and tabs dropped on the window would open behind it, out of sight,
// with the keys: it takes none.
void TestFigureLightbox::dropsWaitTillItCloses()
{
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    const QString other = write(QStringLiteral("other.md"), "# Other\n");
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    // A file.
    QMimeData file;
    file.setUrls({QUrl::fromLocalFile(other)});
    const QPointF at(window->width() / 2, window->height() / 2);
    QDragEnterEvent enter(at, Qt::CopyAction, &file, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &enter);
    QVERIFY(!enter.isAccepted());
    QDropEvent dropped(at, Qt::CopyAction, &file, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &dropped);
    QVERIFY(!dropped.isAccepted());
    settle();
    QCOMPARE(window->tabs(), QList<DocumentTab *>{notes});
    QVERIFY(box && box->isVisible());
    // A tab (from another window).
    std::unique_ptr<QMimeData> tab(EditorGroup::mimeForTabs({notes}));
    QDragEnterEvent tabEnter(at, Qt::MoveAction, tab.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &tabEnter);
    QVERIFY(!tabEnter.isAccepted());
    QVERIFY(box && box->isVisible());
    // Closed, the window takes them again.
    box->dismiss();
    settle();
    QDragEnterEvent again(at, Qt::CopyAction, &file, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &again);
    QVERIFY(again.isAccepted());
}

// A file opened from outside (the file manager, another launch) in this
// window is shown: the floating figure closes for it.
void TestFigureLightbox::aFileOpenedFromOutsideClosesIt()
{
    ExternalFiles router(*qApp);
    Settings::instance().reset(key::externalFilesWindow);
    MainWindow *window = pictureWindow();
    DocumentTab *notes = window->currentTab();
    const QString other = write(QStringLiteral("other.md"), "# Other\n");
    QVERIFY(clickPicture(notes));
    settle();
    QPointer<FigureLightbox> box = window->lightbox();
    QVERIFY(box);
    QEvent activate(QEvent::WindowActivate);
    QCoreApplication::sendEvent(window, &activate);
    router.finishStartup();
    router.request({other});
    settle();
    QVERIFY(!box);
    QVERIFY(!window->lightbox());
    QCOMPARE(window->tabCount(), 2);
    QCOMPARE(window->currentTab()->path(), QFileInfo(other).absoluteFilePath());
    QVERIFY(window->menuBar()->isEnabled());
    // The keys are the opened document's, and Escape is its own again.
    QWidget *focus = QApplication::focusWidget();
    QVERIFY(focus && window->currentTab()->isAncestorOf(focus));
}

void TestFigureLightbox::screenshots()
{
    const QString dir = qEnvironmentVariable("VN_SCREENSHOT_DIR");
    if (dir.isEmpty())
        QSKIP("VN_SCREENSHOT_DIR not set");
    QVERIFY(QDir().mkpath(dir));
    Settings::instance().setValue(key::outline, true);
    MainWindow *window = diagramWindow(
        "A short note on how the network learns from self-play.\n\n"
        "```mermaid\nflowchart TD\n  S[State s] --> E[Shared encoder]\n  E --> V[Value prediction v]\n"
        "  E --> P[Policy prediction p]\n  V --> SE[Squared error]\n  P --> CE[Cross-entropy]\n"
        "  M[MCTS policy target] --> CE\n  Z[Observed return target] --> SE\n  SE --> L[Weighted total loss]\n"
        "  CE --> L\n  R[L2 parameter penalty] --> L\n```\n");
    DocumentTab *notes = window->currentTab();
    QVERIFY(clickPicture(notes));
    settle();
    FigureLightbox *box = window->lightbox();
    QVERIFY(box);
    QTest::mouseMove(box, QPoint(4, 4));
    settle();
    QVERIFY(window->grab().save(QDir(dir).filePath(QStringLiteral("lightbox-light.png"))));

    // Dark colours (custom colours of the theme: there is no dark theme of
    // its own).
    const QString themeId = theme::currentThemeId();
    const QList<std::pair<const char *, QColor>> dark = {
        {"menuBar", QColor(0x2b2b2b)},  {"menu", QColor(0x2b2b2b)},        {"menuHover", QColor(0x094771)},
        {"menuHoverText", Qt::white},    {"tabStrip", QColor(0x252526)},    {"statusBar", QColor(0x2d2d2d)},
        {"activeTab", QColor(0x1e1e1e)}, {"inactiveTab", QColor(0x2d2d2d)}, {"inactiveTabText", QColor(0x9d9d9d)},
        {"sideBar", QColor(0x252526)},   {"sideBarHover", QColor(0x2a2d2e)}, {"panelTitle", QColor(0x3c3c3c)},
        {"divider", QColor(0x454545)},   {"surface", QColor(0x252526)},     {"button", QColor(0x333333)},
        {"buttonHover", QColor(0x3e3e3e)}, {"editor", QColor(0x1e1e1e)},    {"text", QColor(0xd4d4d4)},
        {"mutedText", QColor(0x9d9d9d)}, {"gutterText", QColor(0x858585)},  {"codeBlock", QColor(0x2a2a2a)},
        {"currentLine", QColor(0x2a2a2a)}, {"activeBlock", QColor(0x2a2d2e)},
    };
    {
        const theme::UpdateBlocker blocker;
        for (const auto &[role, color] : dark)
            Settings::instance().setColorOverride(themeId, QString::fromLatin1(role), color);
    }
    // The diagram is drawn again in the new colours, on a worker.
    QTest::qWait(300);
    QTRY_VERIFY_WITH_TIMEOUT(!notes->visualView()->hasPendingDiagrams(), 60000);
    QTest::qWait(500);
    settle();
    QVERIFY(window->grab().save(QDir(dir).filePath(QStringLiteral("lightbox-dark.png"))));
    {
        const theme::UpdateBlocker blocker;
        for (const auto &[role, color] : dark)
            Settings::instance().resetColorOverride(themeId, QString::fromLatin1(role));
    }
}

// Keep tests away from the user's settings file.
static void useTestSettings()
{
    static QTemporaryDir dir;
    vn::Settings::instance().useFile(dir.filePath(QStringLiteral("settings.ini")));
}
Q_COREAPP_STARTUP_FUNCTION(useTestSettings)

QTEST_MAIN(TestFigureLightbox)
#include "test_figure_lightbox.moc"
