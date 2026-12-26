#pragma once

#include "DocumentTab.h"
#include "DragGeometry.h"

#include <QHash>
#include <QJsonObject>
#include <QMainWindow>
#include <QMap>
#include <QPoint>
#include <QPointer>
#include <QSet>

#include <functional>
#include <optional>

class QAction;
class QActionGroup;
class QDockWidget;
class QLabel;
class QMenu;
class QSplitter;
class QTimer;
class QToolButton;
class QTreeWidget;
class QUrl;
template<typename T> class QFutureWatcher;

namespace vn {

class EditorGroup;
class EvenSplitter;
class ItemTab;
class FigureLightbox;
struct ItemRequest;

// One heading of the outline: what core::outline returns, as Qt types.
struct OutlineHeading
{
    int level;
    int line;
    QString text;

    bool operator==(const OutlineHeading &) const = default;
};

// The outline of a file's text as it was at TextFile::changeSerial() `serial`.
struct OutlineSnapshot
{
    quint64 serial = 0;
    QList<OutlineHeading> headings;
};

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    void newFile();
    // Shows `path` in a new tab, or the tab that already shows it. A file
    // from TextFile::largeLoadBytes up loads on a worker thread without
    // blocking the window: this returns true at once and the tab follows
    // (tabs of such files appear in the order they were asked for; a failure
    // is reported then). `opened` is called with the tab when it shows the
    // file, at once for a small file; never if the load fails or the window
    // closes first. A figure floating over the window closes first.
    bool openFile(const QString &path, std::function<void(DocumentTab *)> opened = {});
    // Whether files are still loading in the background.
    bool isOpening() const { return !m_pendingOpens.isEmpty(); }
    // Takes ownership of a tab from another window.
    void adoptTab(DocumentTab *tab);
    // A session restore's big file, which `file` loads (TextFile::loadAsync)
    // without blocking the window, as openFile() does. Its tab comes once it
    // has: set up by prepare(), then put where tab `id` of the grid given to
    // restoreGrid() goes (and shown if it was the current one there), or in
    // the active group. Until then the session stores `entry` for it, in that
    // place. Nothing comes if the load fails, as for a missing file.
    void restoreLater(int id, const std::shared_ptr<TextFile> &file, const QString &path, const QJsonObject &entry,
                      std::function<void(DocumentTab *)> prepare);
    // The session entries of tabs restoreLater() has not placed yet; `key`
    // stands for one in saveGrid().
    struct PendingSessionTab
    {
        const void *key;
        QJsonObject entry;
    };
    QList<PendingSessionTab> pendingSessionTabs() const;
    // While a restore places its tabs, the tab that happens to be current in
    // a group is not read (a deferred one, DocumentTab::setDeferred); when
    // this is turned off again the current tab of each group is.
    void setHoldLoads(bool hold);

    // Editor groups, in a grid of nested splitters like VS Code's editor
    // part. groups() lists them in reading order (GroupsOrder.GRID_APPEARANCE);
    // mainGroup() is the first. The active group is the one last clicked or
    // focused; commands, status bar and outline follow its current tab.
    QList<EditorGroup *> groups() const;
    EditorGroup *mainGroup() const;
    EditorGroup *activeGroup() const { return m_activeGroup; }
    EditorGroup *groupOf(DocumentTab *tab) const;
    void activateGroup(EditorGroup *group);
    using SplitDirection = dragGeometry::SplitDirection;
    // A new empty group beside `reference` (editorPart.ts addGroup()); None
    // returns `reference`.
    EditorGroup *addGroup(EditorGroup *reference, SplitDirection direction);
    // Split Editor: a new group beside the active one showing its current
    // tab, or its selected tabs (editorCommands.ts splitEditor()).
    void splitEditor(SplitDirection direction);
    // Focus Next / Previous Editor Group, in grid order, wrapping around.
    void focusNextGroup(int step);
    DocumentTab *currentTab() const;
    // Moves a tab of this or another window into `group` of this window at
    // `index` (negative: end) and makes it current. A window left without tabs
    // by the move closes without prompting.
    void receiveTab(DocumentTab *tab, EditorGroup *group, int index);
    // Opens another view of `tab`'s file in `group` at `index`, or, if the
    // group already shows that file, makes that tab current. Returns the tab.
    DocumentTab *copyTab(DocumentTab *tab, EditorGroup *group, int index);
    // A drop of `tabs` on `target`: at `index` of its strip (negative: end),
    // or into a new group beside it for a split, moved or copied
    // (editorDropTarget.ts handleDrop()).
    void dropTabs(const QList<DocumentTab *> &tabs, EditorGroup *target, int index, SplitDirection split, bool copy);
    // With closeIfEmpty (a tab dragged out) this window closes if it has no
    // tabs left.
    void moveTabToNewWindow(DocumentTab *tab, std::optional<QPoint> globalPos = std::nullopt,
                            bool closeIfEmpty = false);
    // One new window with all `tabs`, moved or (copy) as other views of them.
    MainWindow *moveTabsToNewWindow(const QList<DocumentTab *> &tabs, std::optional<QPoint> globalPos = std::nullopt,
                                    bool closeIfEmpty = false, bool copy = false);

    // Where a new item opens (key::figureClick): over this window with the
    // rest dimmed (FigureLightbox), in a tab of the group to the right of the
    // document's (made by a split if there is none, without taking the focus
    // from the document), or in a window of its own.
    enum class ItemPlace { Floating, Tab, Window };
    static ItemPlace itemPlace();
    // A picture, diagram, table or equation of `document` (a tab of this
    // window) asked for on its own: shown where `place` says (itemPlace()
    // without one). If that item of the document is open already, as a tab,
    // a window of its own or floating, it is brought forward instead. Null
    // if nothing could be shown.
    ItemTab *openItem(DocumentTab *document, const ItemRequest &request);
    ItemTab *openItem(DocumentTab *document, const ItemRequest &request, ItemPlace place);
    // The floating view open over this window, if any.
    FigureLightbox *lightbox() const;
    // The floating view's Open as Tab (where openItem puts a tab) and Open
    // in New Window (as big as it was, where it was): the same item, zoom
    // and all.
    void lightboxToTab();
    void lightboxToWindow();
    // The item tabs of this window, in grid order (not those in windows of
    // their own).
    QList<ItemTab *> itemTabs() const;
    // The group showing a tab's page, of any kind.
    EditorGroup *groupOfPage(const QWidget *page) const;
    // Brings the item's document forward with the item's lines selected.
    void showInDocument(ItemTab *item);
    // Takes an item tab off its strip into an ordinary window of its own.
    void moveItemToNewWindow(ItemTab *item, std::optional<QPoint> globalPos = std::nullopt);
    // Moves an item tab of this or another window into `group` of this
    // window at `index` (negative: end) and makes it current.
    void receiveItem(ItemTab *item, EditorGroup *group, int index);

    // The grid for the session: splitters with their orientation and sizes,
    // groups with their tabs (as ids from `ids`; others are left out) and
    // current tab, and which group is active. Tabs still to be restored are
    // in their places as ids from `pending` (keys of pendingSessionTabs()).
    QJsonObject saveGrid(const QHash<DocumentTab *, int> &ids, const QHash<const void *, int> &pending = {}) const;
    // Rebuilds the grid saveGrid() wrote and places `tabs` (by id) in it; tabs
    // it does not mention, and all of them for an empty `grid` (sessions from
    // before the grid), go to the active group in id order.
    void restoreGrid(const QJsonObject &grid, const QMap<int, DocumentTab *> &tabs);

    // Which tabs a close request affects, relative to the tab at `index`
    // (of any kind; item tabs are never modified, so Saved takes them too).
    enum class CloseScope { This, Others, Right, Saved, All };
    // Stops at the first tab whose unsaved-changes prompt is cancelled.
    bool closeTabs(int index, CloseScope scope);
    // Document tabs (not item tabs).
    int tabCount() const;
    // Document tabs of every group in grid order, each in strip order, for
    // the session (item tabs are not restored).
    QList<DocumentTab *> tabs() const;
    // Index into tabs() of the active group's current tab, or -1.
    int currentTabIndex() const;
    void setCurrentTabIndex(int index);
    // Asks to save a modified tab; false if the user cancelled.
    bool confirmDiscard(DocumentTab *tab);

    // A save found the file changed on disk since it was loaded or saved.
    enum class SaveConflictChoice { Overwrite, Revert, Cancel };
    // Tests answer the conflict prompt through this instead of a dialog;
    // an empty function restores the dialog.
    static void setSaveConflictHandler(std::function<SaveConflictChoice(DocumentTab *)> handler);
    // Links that would run a program (md::isLaunchable files, schemes other
    // than http, https, mailto and file) ask first. Tests answer through the
    // confirmer (given the path or URL shown; true opens) instead of a
    // dialog, and catch what links hand to the OS through the opener instead
    // of QDesktopServices::openUrl. Empty functions restore the defaults.
    static void setLaunchConfirmer(std::function<bool(const QString &)> confirmer);
    // For tests: answers the question asked before a very big file is opened.
    static void setLargeOpenConfirmer(std::function<bool(const QString &)> confirmer);
    static void setUrlOpener(std::function<void(const QUrl &)> opener);

    // Outline bookkeeping, for tests. outlineParses() counts the documents
    // parsed for the outline (not the ones it served from its cache);
    // outlineBusy() is true while a large document is parsed off the GUI thread.
    int outlineParses() const { return m_outlineParses; }
    bool outlineBusy() const { return m_outlineJobRunning; }

protected:
    bool event(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    // The window's commands' shortcuts while a figure floats (lightboxTakes).
    bool eventFilter(QObject *watched, QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    QAction *makeAction(const QString &id);
    QAction *makeAction(const QString &id, std::function<void()> slot);
    QAction *action(const QString &id) const;
    void createActions();
    void createMenus();
    void createOutline();
    void createStatusBar();

    EditorGroup *createGroup();
    EvenSplitter *createSplitter(Qt::Orientation orientation);
    // Takes an empty group out of the grid, unless it is the only one
    // (workbench.editor.closeEmptyGroups, on by default).
    void removeGroupIfEmpty(EditorGroup *group);
    // A splitter left with one pane gives way to it.
    void collapse(EvenSplitter *splitter);
    // A new group beside `group` with other views of those of `tabs` it shows.
    EditorGroup *splitTabs(EditorGroup *group, const QList<DocumentTab *> &tabs, SplitDirection direction);
    QJsonObject saveNode(QWidget *node, const QHash<DocumentTab *, int> &ids,
                         const QHash<const void *, int> &pending) const;
    // Builds `node` as the last pane of `parent` and fills its groups.
    void restoreNode(const QJsonObject &node, EvenSplitter *parent, const QMap<int, DocumentTab *> &tabs,
                     QSet<DocumentTab *> &placed);
    // Puts tab `id` of a restored grid in `group`, or notes that a tab still
    // loading for it (restoreLater()) goes there.
    void placeRestored(int id, EditorGroup *group, const QMap<int, DocumentTab *> &tabs, QSet<DocumentTab *> &placed);
    void wireGroup(EditorGroup *group);
    void addTab(DocumentTab *tab, EditorGroup *group = nullptr, int index = -1);
    // Puts an item tab on `group`'s strip (without making it current).
    void addItem(ItemTab *item, EditorGroup *group, int index);
    // Takes an item tab off its strip, neither closed nor deleted.
    void detachItem(ItemTab *item);
    // Closes the item tabs, windows and floating views of `tab`, in any
    // window.
    static void closeItemsOf(const DocumentTab *tab);
    // Closes an item wherever it is shown.
    static void closeItem(ItemTab *item);
    // A new item (of no window) in a tab beside `home`, the group of its
    // document.
    void placeBeside(ItemTab *item, EditorGroup *home);
    // A new item floating over this window (closing one floating already).
    void showLightbox(ItemTab *item);
    // While a figure floats over this window, its commands are the figure's
    // or none (the document under it is out of reach, as under a dialog):
    // true if command `id` is not to run. The zoom commands, Move and Copy
    // to New Window (the figure), Full Screen, Close Window and Quit run;
    // Close Tab closes the floating view; the rest do nothing.
    bool lightboxTakes(const QString &id);
    // Makes an item tab current in its group, or raises its window.
    static void revealItem(ItemTab *item);
    // The group beside `group` on its right in the grid, if any.
    EditorGroup *rightNeighbour(EditorGroup *group) const;
    void showItemContextMenu(EditorGroup *group, ItemTab *item, const QPoint &globalPos);
    // Stops this window tracking the tab and removes it from its group; the
    // tab is neither closed nor deleted.
    void detachTab(DocumentTab *tab);
    void createSplitButton(EditorGroup *group);
    // The mode action that shows how `tab` is shown (its mode and lock).
    QAction *modeAction(const DocumentTab *tab) const;
    void openWithDialog();
    bool save(DocumentTab *tab);
    bool saveAs(DocumentTab *tab);
    // File > Pack into One File: asks where, and makes the pack on a helper
    // thread. The document stays as it is (pack/PackDocument.h). Of an open
    // pack: a clean copy of it.
    void packDocument(DocumentTab *tab);
    // After a pack was opened: says so if pictures in it were left out.
    void showPackNotice(TextFile *file);
    // Opens the Print window for the tab (a snapshot of its text).
    void print(DocumentTab *tab);
    SaveConflictChoice askSaveConflict(DocumentTab *tab);
    // Asks and acts; true when nothing is left unsaved.
    bool resolveSaveConflict(DocumentTab *tab);
    bool closeTab(EditorGroup *group, int index, bool closingAfterDrag = false);
    bool closeIfNoTabs(bool closingAfterDrag = false);
    // Set when the last tab went while files were still loading: whether it
    // was dragged out (see closeIfNoTabs).
    std::optional<bool> m_closeWhenOpened;
    bool closeTabs(EditorGroup *group, int index, CloseScope scope);
    void showTabContextMenu(EditorGroup *group, int index, const QPoint &globalPos);
    void revealInFileManager(const QString &path);
    // Pops the menu up just above a status bar cell.
    void popupAboveCell(QMenu *menu, QWidget *cell);
    void showIndentationMenu();
    void showLineEndingMenu();
    void showEncodingMenu();
    void showLanguageMenu();
    bool reopenWithEncoding(DocumentTab *tab, const DocumentTab::Encoding &encoding);
    // locked: the Visual Editor's lock (View Only), for the Visual mode.
    void setViewMode(DocumentTab::ViewMode mode, bool locked = false);
    void zoom(int steps);
    void showZoomPopup();
    void goToLine();
    void showPreferences(const QString &page);
    void onSettingChanged(const QString &key);
    void fillRecentMenu();
    void openLink(DocumentTab *tab, const QString &url);
    // Asks before a link runs `target` (a native path or a URL), naming
    // `fileName` (the file's own name, for a path) on a line of its own.
    // What a launch prompt warns of: a program that runs, or a file another
    // app opens (which may run code too).
    enum class LaunchKind { Program, OtherApp };
    bool confirmLaunch(const QString &target, const QString &fileName = {}, LaunchKind kind = LaunchKind::Program);
    bool confirmLargeOpen(const QString &path, qint64 size);
    static void openUrl(const QUrl &url);

    // Auto save: writes a modified tab that has a path; failures only reach
    // the status bar.
    QTimer *autoSaveTimer(DocumentTab *tab) const;
    void autoSave(DocumentTab *tab);
    void autoSaveAll();
    void applyAutoSave();

    void onCurrentTabChanged();
    void updateTabTitle(DocumentTab *tab);
    void updateStatus();
    void fitStatusBar();
    void showMoreStatusMenu();
    void updateOutline();
    void updateOutlineVisibility();
    // This window only; also remembered for windows opened later.
    void setOutlineShown(bool on);
    void showOutline(TextFile *file, const OutlineSnapshot &snapshot);
    void clearOutline();
    void startOutlineJob(DocumentTab *tab);
    void finishOutlineJob();
    // The headings of `tab`'s text: from the cache while the text is
    // unchanged, otherwise parsed (and cached).
    const OutlineSnapshot &outlineOf(DocumentTab *tab);
    const OutlineSnapshot *availableOutline(TextFile *file);
    const OutlineSnapshot &cacheOutline(TextFile *file, const OutlineSnapshot &snapshot);
    void updateModeControls();
    // Enables the Table menu items that apply to the caret (while it is open).
    void updateTableActions();
    void insertTable();

    QPointer<DocumentTab> m_previousTab;
    QPointer<FigureLightbox> m_lightbox;
    // The grid's root; a group or a splitter of the other orientation in
    // each pane, never two nested splitters of one orientation.
    EvenSplitter *m_root;
    EditorGroup *m_activeGroup = nullptr;
    // Most recently active first (GroupsOrder.MOST_RECENTLY_ACTIVE).
    QList<EditorGroup *> m_groupHistory;
    bool m_removingTab = false;
    bool m_holdLoads = false;

    QDockWidget *m_outlineDock;
    QTreeWidget *m_outline;
    QTimer *m_statusTimer; // The status bar after a change of the text.
    QTimer *m_outlineTimer;
    // What the outline shows: the file and its TextFile::changeSerial().
    QPointer<TextFile> m_outlineFile;
    quint64 m_outlineSerial = 0;
    // The headings the tree was built from, to leave it alone when the next
    // outline has the same.
    QList<OutlineHeading> m_outlineShown;
    // A branch was collapsed since the tree was built.
    bool m_outlineCollapsed = false;
    // The last outline of every file, so that switching tabs, or rebuilding
    // for text that did not change, parses nothing.
    // Entries of closed files are dropped when the next one is added.
    struct CachedOutline
    {
        QPointer<TextFile> file;
        OutlineSnapshot snapshot;
    };
    QHash<const TextFile *, CachedOutline> m_outlineCache;
    int m_outlineParses = 0;
    // Large documents are parsed on a worker thread, one at a time.
    QFutureWatcher<OutlineSnapshot> *m_outlineWatcher;
    QPointer<TextFile> m_outlineJobFile;
    bool m_outlineJobRunning = false;
    // A rebuild was asked for while the job ran.
    bool m_outlineJobSkipped = false;
    QSet<QString> m_printsNotKept; // Documents whose prints could not be recorded: said already
    // Cached key::autoSave, read on every keystroke otherwise.
    QString m_autoSaveMode;

    // Files loading on worker threads (openFile(), restoreLater()), in the
    // order asked.
    struct PendingOpen
    {
        std::shared_ptr<TextFile> file;
        QString path;
        // After the tab is added (openFile()), or before (restoreLater()).
        std::function<void(DocumentTab *)> opened;
        bool finished = false;
        bool ok = false;
        // A restored tab's id in the grid (-1 for openFile()), what the
        // session stores for it meanwhile, and where it goes: before the
        // first of `before` (restored after it) still in `group`. `order`
        // is its place among all restored tabs.
        int restoreId = -1;
        QJsonObject sessionEntry;
        QPointer<EditorGroup> group;
        QList<QPointer<DocumentTab>> before;
        int order = -1;
        bool current = false;
    };
    void watchLoad(const std::shared_ptr<PendingOpen> &pending);
    void finishPendingOpens();
    void addRestoredTab(const PendingOpen &entry);
    QList<std::shared_ptr<PendingOpen>> m_pendingOpens;
    int m_restoreOrder = 0;

    QActionGroup *m_modeGroup;
    QAction *m_modeSource;
    QAction *m_modeSourceVisual;
    QAction *m_modeVisual;
    QAction *m_modeViewOnly; // The Visual Editor, locked.
    QAction *m_outlineAction;
    QAction *m_splitAction;
    QAction *m_wrapAction;
    QAction *m_columnsAction;
    QAction *m_statusBarAction;
    QHash<QString, QAction *> m_actions;
    QMenu *m_layoutMenu = nullptr; // View > Reading Layout
    QMenu *m_recentMenu = nullptr;
    QMenu *m_insertTableMenu = nullptr;

    // The mode buttons (Markdown only), then Scroll | Columns: the first
    // cells of the status bar's row. The mode buttons show the mode actions.
    QWidget *m_modeSwitch;
    QWidget *m_viewSwitch;
    QToolButton *m_scrollButton;
    QToolButton *m_columnsButton;
    QLabel *m_range; // The lines on screen, in columns.
    QLabel *m_position;
    QLabel *m_indentation;
    QLabel *m_zoom;
    QLabel *m_lineEnding;
    QLabel *m_encoding;
    QLabel *m_language;
    QLabel *m_moreStatus = nullptr; // "…": the cells hidden for want of room.
    // The cells the file has, in their order; those that fit show.
    QList<QLabel *> m_statusCells;
};

} // namespace vn
