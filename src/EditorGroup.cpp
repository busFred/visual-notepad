#include "EditorGroup.h"

#include "DocumentTab.h"
#include "Theme.h"
#include "TouchContextMenu.h"
#include "WelcomeView.h"

#include <QApplication>
#include <QCursor>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QStackedWidget>
#include <QTimer>
#include <QTabBar>
#include <QVBoxLayout>

namespace vn {

// QT_LOGGING_RULES="vn.drag.debug=true" traces tab drags.
Q_LOGGING_CATEGORY(lcDrag, "vn.drag", QtWarningMsg)

// Set when one of our groups takes a dragged tab. Other applications may
// report a drop of our private format as accepted (Chromium-based windows
// do), so QDrag's result alone can't tell "dropped outside our windows".
static bool s_tabDropTaken = false;

namespace {

constexpr int stripHeight = 32;

// Paints the strip background and the divider under the tabs; the active tab
// covers the divider so it joins the editor below.
class TabStrip : public QWidget
{
public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), theme::color(theme::Role::tabStrip));
        painter.fillRect(QRect(0, height() - 1, width(), 1), theme::color(theme::Role::divider));
    }
};

// Translucent wash over the group body while a tab is dragged over it.
class DropOverlay : public QWidget
{
public:
    explicit DropOverlay(QWidget *parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

    // Shown in the middle of the shade, e.g. what a drop there will do.
    void setCaption(const QString &caption)
    {
        if (caption == m_caption)
            return;
        m_caption = caption;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        QColor color = theme::color(theme::Role::selection);
        color.setAlphaF(0.4);
        painter.fillRect(rect(), color);
        if (m_caption.isEmpty())
            return;
        QFont font = painter.font();
        font.setPointSizeF(font.pointSizeF() * 1.3);
        painter.setFont(font);
        const QFontMetrics metrics(font);
        const QSize text = metrics.size(Qt::TextSingleLine, m_caption);
        const int padX = metrics.height();
        const int padY = metrics.height() / 2;
        QRect box(QPoint(0, 0), text + QSize(2 * padX, 2 * padY));
        box.moveCenter(rect().center());
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(theme::color(theme::Role::accentBorder));
        painter.setBrush(theme::color(theme::Role::surface));
        painter.drawRoundedRect(box, padY, padY);
        painter.setPen(theme::color(theme::Role::text));
        painter.drawText(box, Qt::AlignCenter, m_caption);
    }

private:
    QString m_caption;
};

// Insertion marker between tabs.
class DropMarker : public QWidget
{
public:
    explicit DropMarker(QWidget *parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

protected:
    void paintEvent(QPaintEvent *) override { QPainter(this).fillRect(rect(), theme::color(theme::Role::accent)); }
};

// Marks the selected tabs besides the current one, as VS Code paints them
// with tab.selectedBackground (by default the inactive list selection).
class TabBar : public QTabBar
{
public:
    TabBar(const EditorGroup *group, QWidget *parent)
        : QTabBar(parent)
        , m_group(group)
    {
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QTabBar::paintEvent(event);
        // Nearly always nothing is multi-selected: skip the painter then.
        const QList<int> indexes = m_group->extraSelectedIndexes();
        if (indexes.isEmpty())
            return;
        QColor color = theme::color(theme::Role::selection);
        color.setAlphaF(0.35);
        QPainter painter(this);
        for (const int i : indexes) {
            if (i != currentIndex())
                painter.fillRect(tabRect(i), color);
        }
    }

private:
    const EditorGroup *m_group;
};

EditorGroup *groupAround(QWidget *widget)
{
    for (; widget; widget = widget->parentWidget()) {
        if (auto *group = qobject_cast<EditorGroup *>(widget))
            return group;
    }
    return nullptr;
}

// Editors accept text drops themselves and would hide a tab drag from the
// group, so tab drags over any descendant are routed to the group here.
class DragRouter : public QObject
{
public:
    using QObject::QObject;

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        const auto type = event->type();
        if (type != QEvent::DragEnter && type != QEvent::DragMove && type != QEvent::Drop
            && type != QEvent::DragLeave)
            return false;
        auto *widget = qobject_cast<QWidget *>(watched);
        EditorGroup *group = groupAround(widget);
        // The group's own handlers deal with events aimed at it.
        if (!group || group == widget)
            return false;
        if (type == QEvent::DragLeave) {
            group->hideDropHints();
            return false;
        }
        auto *drop = static_cast<QDropEvent *>(event);
        if (!drop->mimeData()->hasFormat(EditorGroup::tabMimeType()))
            return false;
        group->handleTabDrag(drop, widget->mapTo(group, drop->position().toPoint()));
        return true;
    }
};

QHash<quint64, QPointer<QWidget>> &tabRegistry()
{
    static QHash<quint64, QPointer<QWidget>> registry;
    return registry;
}

} // namespace

QString EditorGroup::tabMimeType()
{
    return QStringLiteral("application/x-visnotepad-tab");
}

QMimeData *EditorGroup::mimeForTab(DocumentTab *tab)
{
    return mimeForTabs({tab});
}

QMimeData *EditorGroup::mimeForTabs(const QList<DocumentTab *> &tabs)
{
    return mimeForPages(QList<QWidget *>(tabs.cbegin(), tabs.cend()));
}

QMimeData *EditorGroup::mimeForPages(const QList<QWidget *> &pages)
{
    static quint64 lastId = 0;
    auto &registry = tabRegistry();
    // Forget tabs that were destroyed since earlier drags.
    registry.removeIf([](auto it) { return it.value().isNull(); });
    QByteArrayList ids;
    for (QWidget *tab : pages) {
        const quint64 id = ++lastId;
        registry.insert(id, tab);
        ids.append(QByteArray::number(id));
    }
    auto *mime = new QMimeData;
    mime->setData(tabMimeType(), ids.join(','));
    return mime;
}

DocumentTab *EditorGroup::tabForId(quint64 id)
{
    return qobject_cast<DocumentTab *>(pageForId(id));
}

QWidget *EditorGroup::pageForId(quint64 id)
{
    return tabRegistry().value(id).data();
}

QWidget *EditorGroup::itemForMime(const QMimeData *mime)
{
    if (!mime)
        return nullptr;
    const QByteArrayList ids = mime->data(tabMimeType()).split(',');
    for (const QByteArray &text : ids) {
        bool ok = false;
        const quint64 id = text.toULongLong(&ok);
        if (QWidget *page = ok ? pageForId(id) : nullptr; page && !qobject_cast<DocumentTab *>(page))
            return page;
    }
    return nullptr;
}

QList<DocumentTab *> EditorGroup::tabsForMime(const QMimeData *mime)
{
    QList<DocumentTab *> result;
    if (!mime)
        return result;
    const QByteArrayList ids = mime->data(tabMimeType()).split(',');
    for (const QByteArray &text : ids) {
        bool ok = false;
        const quint64 id = text.toULongLong(&ok);
        if (DocumentTab *tab = ok ? tabForId(id) : nullptr; tab && !result.contains(tab))
            result.append(tab);
    }
    return result;
}

EditorGroup::EditorGroup(QWidget *parent)
    : QWidget(parent)
    , m_strip(new TabStrip(this))
    , m_tabBar(new TabBar(this, m_strip))
    , m_actions(new QHBoxLayout)
    , m_body(new QStackedWidget(this))
    , m_tabs(new QStackedWidget(m_body))
    , m_dropOverlay(new DropOverlay(this))
    , m_dropMarker(new DropMarker(m_strip))
{
    setAcceptDrops(true);
    static const auto *router = [] {
        auto *r = new DragRouter(qApp);
        qApp->installEventFilter(r);
        return r;
    }();
    Q_UNUSED(router);

    m_strip->setObjectName(QStringLiteral("TabStrip"));
    m_strip->setFixedHeight(stripHeight);

    m_tabBar->setDocumentMode(true);
    m_tabBar->setDrawBase(false);
    m_tabBar->setExpanding(false);
    m_tabBar->setMovable(true);
    m_tabBar->setTabsClosable(true);
    m_tabBar->setUsesScrollButtons(true);
    m_tabBar->setElideMode(Qt::ElideNone);

    m_actions->setContentsMargins(0, 0, 8, 1);
    m_actions->setSpacing(6);

    auto *stripLayout = new QHBoxLayout(m_strip);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    stripLayout->setSpacing(0);
    stripLayout->addWidget(m_tabBar, 0, Qt::AlignBottom);
    stripLayout->addStretch(1);
    stripLayout->addLayout(m_actions);

    m_body->addWidget(m_tabs);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_strip);
    layout->addWidget(m_body, 1);

    connect(m_tabBar, &QTabBar::currentChanged, this, [this](int index) {
        if (index >= 0)
            m_tabs->setCurrentIndex(index);
        // Any other way of changing tabs drops the selection
        // (editorGroupView.ts doOpenEditor() without inactiveSelection).
        if (!m_selecting)
            m_selection.clear();
        if (DocumentTab *current = tab(index)) {
            m_recent.removeAll(current);
            m_recent.prepend(current);
        }
        updateEmpty();
        Q_EMIT currentChanged(index);
    });
    connect(m_tabBar, &QTabBar::tabCloseRequested, this, &EditorGroup::tabCloseRequested);
    m_tabBar->setContextMenuPolicy(Qt::CustomContextMenu);
    touch::enableContextMenu(m_tabBar);
    connect(m_tabBar, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const int index = m_tabBar->tabAt(pos);
        if (index >= 0)
            Q_EMIT tabContextMenuRequested(index, m_tabBar->mapToGlobal(pos));
    });
    m_tabBar->installEventFilter(this);
    m_strip->installEventFilter(this);
    connect(m_tabBar, &QTabBar::tabMoved, this, [this](int from, int to) {
        QWidget *widget = m_tabs->widget(from);
        m_tabs->removeWidget(widget);
        m_tabs->insertWidget(to, widget);
        m_tabs->setCurrentIndex(m_tabBar->currentIndex());
    });

    updateEmpty();
}

int EditorGroup::count() const
{
    return m_tabBar->count();
}

int EditorGroup::currentIndex() const
{
    return m_tabBar->currentIndex();
}

DocumentTab *EditorGroup::tab(int index) const
{
    return qobject_cast<DocumentTab *>(m_tabs->widget(index));
}

DocumentTab *EditorGroup::currentTab() const
{
    return tab(currentIndex());
}

int EditorGroup::indexOf(DocumentTab *tab) const
{
    return m_tabs->indexOf(tab);
}

QWidget *EditorGroup::page(int index) const
{
    return m_tabs->widget(index);
}

QWidget *EditorGroup::currentPage() const
{
    return page(currentIndex());
}

int EditorGroup::indexOfPage(const QWidget *page) const
{
    return page ? m_tabs->indexOf(page) : -1;
}

int EditorGroup::addTab(DocumentTab *tab, const QString &text, int index)
{
    return addPage(tab, text, index);
}

int EditorGroup::addPage(QWidget *page, const QString &text, int index)
{
    if (index < 0 || index > m_tabs->count())
        index = m_tabs->count();
    // Insert the page first so currentChanged sees it.
    m_tabs->insertWidget(index, page);
    m_tabBar->insertTab(index, text);
    updateEmpty();
    return index;
}

void EditorGroup::moveTab(int from, int to)
{
    // Goes through tabMoved, which reorders the pages.
    m_tabBar->moveTab(from, to);
}

void EditorGroup::removeTab(int index)
{
    QWidget *widget = m_tabs->widget(index);
    if (!widget)
        return;
    // Drop the page first so that when the bar announces the new current
    // index, the page list already matches the bar.
    m_tabs->removeWidget(widget);
    widget->setParent(nullptr);
    m_tabBar->removeTab(index);
    m_selection.removeIf([widget](const QPointer<DocumentTab> &tab) { return tab == widget; });
    m_recent.removeIf([widget](const QPointer<DocumentTab> &tab) { return tab == widget; });
    if (m_anchor == widget)
        m_anchor = nullptr;
    updateEmpty();
}

void EditorGroup::setCurrentIndex(int index)
{
    m_tabBar->setCurrentIndex(index);
}

void EditorGroup::setTabText(int index, const QString &text)
{
    m_tabBar->setTabText(index, text);
    m_tabBar->updateGeometry();
}

void EditorGroup::setTabToolTip(int index, const QString &toolTip)
{
    m_tabBar->setTabToolTip(index, toolTip);
}

QList<DocumentTab *> EditorGroup::selectedTabs() const
{
    QList<DocumentTab *> result;
    for (int i = 0; i < count(); ++i) {
        if (isSelected(tab(i)))
            result.append(tab(i));
    }
    return result;
}

bool EditorGroup::isSelected(DocumentTab *tab) const
{
    return tab && indexOf(tab) >= 0 && (tab == currentTab() || m_selection.contains(tab));
}

QList<int> EditorGroup::extraSelectedIndexes() const
{
    QList<int> result;
    for (const QPointer<DocumentTab> &tab : m_selection) {
        if (const int index = tab ? indexOf(tab) : -1; index >= 0)
            result.append(index);
    }
    return result;
}

void EditorGroup::setSelection(DocumentTab *active, const QList<DocumentTab *> &others)
{
    m_selecting = true;
    m_selection.clear();
    for (DocumentTab *other : others) {
        if (other != active && indexOf(other) >= 0)
            m_selection.append(other);
    }
    setCurrentIndex(indexOf(active));
    m_selecting = false;
    m_tabBar->update();
}

void EditorGroup::clearSelection()
{
    m_selection.clear();
    m_tabBar->update();
}

void EditorGroup::clickTab(int index, Qt::KeyboardModifiers modifiers)
{
    DocumentTab *clicked = tab(index);
    if (!clicked)
        return;
    m_clearSelectionOnRelease = false;
    // multiEditorTabsControl.ts handleClickOrTouch(). Qt reports macOS's
    // Command key as Control.
    if (modifiers & Qt::ShiftModifier) {
        DocumentTab *anchor = m_anchor && isSelected(m_anchor) ? m_anchor.data() : currentTab();
        m_anchor = anchor;
        selectBetween(clicked, anchor);
    } else if (modifiers & Qt::ControlModifier) {
        if (isSelected(clicked)) {
            unselect(clicked);
        } else {
            setSelection(clicked, selectedTabs());
            m_anchor = clicked;
        }
    } else if (isSelected(clicked) && selectedTabs().size() > 1) {
        // Kept while the button is down so the selection can be dragged;
        // the release clears it.
        setSelection(clicked, selectedTabs());
        m_clearSelectionOnRelease = true;
    } else {
        setSelection(clicked, {});
    }
}

void EditorGroup::releaseTab()
{
    if (!m_clearSelectionOnRelease)
        return;
    m_clearSelectionOnRelease = false;
    clearSelection();
}

void EditorGroup::selectBetween(DocumentTab *target, DocumentTab *anchor)
{
    // multiEditorTabsControl.ts selectEditorsBetween().
    const int to = indexOf(target);
    const int from = indexOf(anchor);
    if (to < 0 || from < 0)
        return;
    QList<DocumentTab *> selection = selectedTabs();
    // Unselect the run of selected tabs on the anchor's other side.
    for (int i = from;;) {
        i += from < to ? -1 : 1;
        if (i < 0 || i >= count() || !isSelected(tab(i)))
            break;
        selection.removeAll(tab(i));
    }
    for (int i = qMin(from, to); i <= qMax(from, to); ++i) {
        // (Item tabs are never selected besides the current tab.)
        if (tab(i) && !selection.contains(tab(i)))
            selection.append(tab(i));
    }
    selection.removeAll(target);
    setSelection(target, selection);
}

void EditorGroup::unselect(DocumentTab *tab)
{
    // multiEditorTabsControl.ts unselectEditor(): the current tab stays if
    // it is the only one; otherwise the most recent other selected tab
    // takes over.
    DocumentTab *current = currentTab();
    const QList<DocumentTab *> selected = selectedTabs();
    if (tab == current && selected.size() == 1)
        return;
    DocumentTab *next = current;
    if (tab == current) {
        next = nullptr;
        for (const QPointer<DocumentTab> &recent : std::as_const(m_recent)) {
            if (recent && recent != tab && selected.contains(recent.data())) {
                next = recent;
                break;
            }
        }
        for (DocumentTab *other : selected) {
            if (!next && other != tab)
                next = other;
        }
    }
    QList<DocumentTab *> others = selected;
    others.removeAll(tab);
    setSelection(next, others);
}

void EditorGroup::addAction(QWidget *widget)
{
    m_actions->addWidget(widget);
}

bool EditorGroup::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_tabBar || watched == m_strip) {
        const auto type = event->type();
        if (type == QEvent::MouseButtonPress) {
            qCDebug(lcDrag) << "press on" << watched;
            Q_EMIT activated();
            auto *mouse = static_cast<QMouseEvent *>(event);
            m_pressedTab = nullptr;
            if (watched == m_tabBar && mouse->button() == Qt::LeftButton) {
                const int index = m_tabBar->tabAt(mouse->position().toPoint());
                m_pressedTab = page(index);
                if (m_pressedTab)
                    m_pressPos = mouse->position().toPoint();
                // An item tab is not selected with others: the bar only
                // makes it current (and it is dragged alone).
                if (tab(index)) {
                    clickTab(index, mouse->modifiers());
                    // The bar would make the clicked tab current; the
                    // selection already decided which tab is.
                    if (mouse->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier))
                        return true;
                }
            }
        } else if (type == QEvent::MouseButtonRelease) {
            m_pressedTab = nullptr;
            if (watched == m_tabBar && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
                releaseTab();
        } else if (type == QEvent::MouseMove && watched == m_tabBar) {
            qCDebug(lcDrag) << "move" << static_cast<QMouseEvent *>(event)->globalPosition() << "pressed tab" << m_pressedTab;
        }
        if (type == QEvent::MouseMove && m_pressedTab && watched == m_tabBar) {
            // Leaving the strip turns the tab move into a drag to another group
            // or window.
            auto *mouse = static_cast<QMouseEvent *>(event);
            const int slack = QApplication::startDragDistance();
            const QPoint inStrip = m_strip->mapFromGlobal(mouse->globalPosition().toPoint());
            if ((mouse->buttons() & Qt::LeftButton) && !m_strip->rect().adjusted(-slack, -slack, slack, slack).contains(inStrip)) {
                QWidget *dragged = m_pressedTab;
                m_pressedTab = nullptr;
                startDrag(dragged);
                return true;
            }
        }
        if (type == QEvent::MouseButtonRelease || type == QEvent::MouseButtonDblClick) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            // The strip itself only receives clicks outside the tab bar.
            const int index = watched == m_tabBar ? m_tabBar->tabAt(mouse->position().toPoint()) : -1;
            if (event->type() == QEvent::MouseButtonRelease && watched == m_tabBar && mouse->button() == Qt::MiddleButton
                && index >= 0) {
                Q_EMIT tabCloseRequested(index);
                return true;
            }
            if (event->type() == QEvent::MouseButtonDblClick && mouse->button() == Qt::LeftButton && index < 0) {
                Q_EMIT newTabRequested();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

QList<QWidget *> EditorGroup::pagesToDrag(QWidget *page) const
{
    auto *tab = qobject_cast<DocumentTab *>(page);
    // A selected tab takes the whole selection along
    // (multiEditorTabsControl.ts onDragStart); an item tab goes alone.
    if (!tab)
        return {page};
    if (!isSelected(tab))
        return {tab};
    // One copy: the ends of two different lists make no range.
    const QList<DocumentTab *> selected = selectedTabs();
    return QList<QWidget *>(selected.cbegin(), selected.cend());
}

void EditorGroup::startDrag(QWidget *page)
{
    const int index = indexOfPage(page);
    if (index < 0)
        return;
    const QList<QWidget *> dragged = pagesToDrag(page);
    m_clearSelectionOnRelease = false;
    // End QTabBar's own tab move first; the drag takes over from here.
    const QPoint local = m_tabBar->mapFromGlobal(QCursor::pos());
    QMouseEvent release(QEvent::MouseButtonRelease, local, QCursor::pos(), Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(m_tabBar, &release);

    const QRect rect = m_tabBar->tabRect(indexOfPage(page));
    auto *drag = new QDrag(m_tabBar);
    drag->setMimeData(mimeForPages(dragged));
    drag->setPixmap(m_tabBar->grab(rect));
    drag->setHotSpot(dragGeometry::hotSpot(m_pressPos, rect));

    // The drop may close this group's window, so keep guarded handles.
    QPointer<EditorGroup> self(this);
    QList<QPointer<QWidget>> guarded(dragged.cbegin(), dragged.cend());
    qCDebug(lcDrag) << "start drag of tab" << index << "with" << dragged.size() - 1 << "more";
    s_tabDropTaken = false;
    // Copy too, so the cursor shows a copy while Ctrl is held
    // (effectAllowed = 'copyMove').
    const Qt::DropAction result = drag->exec(Qt::MoveAction | Qt::CopyAction, Qt::MoveAction);
    const bool copy = dragGeometry::isCopyOperation(QGuiApplication::queryKeyboardModifiers());
    qCDebug(lcDrag) << "drag finished" << result << "taken by us" << s_tabDropTaken << "copy" << copy;
    // Not taken by any of our windows: like VS Code, the tabs open in a new
    // window wherever they were released, even over another application.
    // Released over one of our own windows (or cancelled there with Escape):
    // nothing happens.
    const bool overOurWindow = QApplication::topLevelAt(QCursor::pos()) != nullptr;
    if (s_tabDropTaken || overOurWindow || !self)
        return;
    QList<DocumentTab *> remaining;
    for (const QPointer<QWidget> &one : std::as_const(guarded)) {
        if (one && self->indexOfPage(one) >= 0) {
            if (auto *document = qobject_cast<DocumentTab *>(one.data()))
                remaining.append(document);
            else
                Q_EMIT self->itemDroppedOutside(one, QCursor::pos());
        }
    }
    if (!remaining.isEmpty())
        Q_EMIT self->tabsDroppedOutside(remaining, QCursor::pos(), copy);
}

int EditorGroup::insertIndexAt(const QPoint &pos) const
{
    if (!m_strip->geometry().contains(pos) || count() == 0)
        return -1;
    // Only the horizontal position matters: the cursor is already on the strip.
    const int x = m_tabBar->mapFrom(this, pos).x();
    for (int i = 0; i < count(); ++i) {
        if (x < m_tabBar->tabRect(i).center().x())
            return i;
    }
    return count();
}

dragGeometry::SplitDirection EditorGroup::dropZoneAt(const QPoint &pos, Qt::KeyboardModifiers modifiers) const
{
    if (!m_strip->isHidden() && m_strip->geometry().contains(pos))
        return dragGeometry::SplitDirection::None;
    const QRect body = m_body->geometry();
    // Splitting on drop is on (workbench.editor.splitOnDragAndDrop); Alt
    // turns it off.
    return dragGeometry::dropZone(pos - body.topLeft(), body.size(),
                                  !dragGeometry::isToggleSplitOperation(modifiers));
}

void EditorGroup::handleTabDrag(QDropEvent *event, const QPoint &pos)
{
    const bool onStrip = !m_strip->isHidden() && m_strip->geometry().contains(pos);
    // On the strip -1 from insertIndexAt only means an empty group: append.
    const int index = onStrip ? insertIndexAt(pos) : -1;
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool copy = dragGeometry::isCopyOperation(modifiers);
    const dragGeometry::SplitDirection zone = dropZoneAt(pos, modifiers);
    const QList<DocumentTab *> dragged = tabsForMime(event->mimeData());
    QWidget *item = dragged.isEmpty() ? itemForMime(event->mimeData()) : nullptr;
    QWidget *first = item ? item : dragged.value(0);
    const bool own = first && indexOfPage(first) >= 0;
    // Tearing off: tabs dropped in the middle of their own group's body,
    // where VS Code does nothing, open in a new window there, as if dropped
    // outside every window. In a maximized window that is the only way out
    // short of the taskbar or another screen. The middle is the same with Alt
    // held (no splits). Not for every page of a window's only group: the new
    // window would just replace this one.
    const QRect body = m_body->geometry();
    const int draggedCount = item ? 1 : int(dragged.size());
    const bool onlyGroup = window()->findChildren<EditorGroup *>().size() == 1;
    const bool tearOff = own && !onStrip
                         && dragGeometry::dropZone(pos - body.topLeft(), body.size()) == dragGeometry::SplitDirection::None
                         && !(onlyGroup && draggedCount >= count());
    // editorDropTarget.ts onDragOver(): moving a group's only tab onto its
    // own body would leave the group empty, so it is not a drop target.
    // (An item tab always moves.)
    const bool refused = !first || (!tearOff && !onStrip && (!copy || item) && own && count() < 2);

    if (event->type() == QEvent::Drop) {
        hideDropHints();
        if (refused) {
            event->ignore();
            return;
        }
        if (tearOff) {
            event->setDropAction(copy && !item ? Qt::CopyAction : Qt::MoveAction);
            event->accept();
            s_tabDropTaken = true;
            const QPoint at = mapToGlobal(pos);
            if (item)
                Q_EMIT itemDroppedOutside(item, at);
            else
                Q_EMIT tabsDroppedOutside(dragged, at, copy);
            return;
        }
        event->setDropAction(copy && !item ? Qt::CopyAction : Qt::MoveAction);
        event->accept();
        s_tabDropTaken = true;
        if (item)
            Q_EMIT itemDropped(item, index, zone);
        else
            Q_EMIT tabsDropped(dragged, index, zone, copy);
        return;
    }

    // Entering is always accepted so the moves keep coming here.
    if (refused && event->type() != QEvent::DragEnter) {
        hideDropHints();
        event->ignore();
        return;
    }
    event->setDropAction(copy ? Qt::CopyAction : Qt::MoveAction);
    event->accept();
    m_dropOverlay->setGeometry(tearOff ? body : dragGeometry::overlayRect(zone, body));
    static_cast<DropOverlay *>(m_dropOverlay)
        ->setCaption(!tearOff               ? QString()
                     : copy && !item ? tr("Copy to New Window")
                                     : tr("Move to New Window"));
    m_dropOverlay->setVisible(!onStrip && !refused);
    m_dropOverlay->raise();
    if (onStrip) {
        const int slot = index < 0 ? 0 : index;
        int x = 0;
        if (count() > 0)
            x = slot < count() ? m_tabBar->tabRect(slot).left() : m_tabBar->tabRect(count() - 1).right() + 1;
        const QPoint at = m_strip->mapFromGlobal(m_tabBar->mapToGlobal(QPoint(x, 0)));
        m_dropMarker->setGeometry(at.x() - 1, 3, 2, stripHeight - 6);
        m_dropMarker->show();
        m_dropMarker->raise();
    } else {
        m_dropMarker->hide();
    }
}

void EditorGroup::hideDropHints()
{
    m_dropOverlay->hide();
    m_dropMarker->hide();
}

void EditorGroup::dragEnterEvent(QDragEnterEvent *event)
{
    // Anything but a tab (e.g. files from the file manager) is the window's.
    // Ignoring the entry lets Qt offer the drag to the parents; it then sends
    // the moves and the drop straight to the window. (Forwarding them from
    // here looped: Qt delivers every move to the widget that took the entry.)
    if (!event->mimeData()->hasFormat(tabMimeType()))
        event->ignore();
    else
        handleTabDrag(event, event->position().toPoint());
}

void EditorGroup::dragMoveEvent(QDragMoveEvent *event)
{
    if (!event->mimeData()->hasFormat(tabMimeType()))
        event->ignore();
    else
        handleTabDrag(event, event->position().toPoint());
}

void EditorGroup::dragLeaveEvent(QDragLeaveEvent *)
{
    hideDropHints();
}

void EditorGroup::dropEvent(QDropEvent *event)
{
    if (!event->mimeData()->hasFormat(tabMimeType()))
        event->ignore();
    else
        handleTabDrag(event, event->position().toPoint());
}

void EditorGroup::mousePressEvent(QMouseEvent *event)
{
    Q_EMIT activated();
    QWidget::mousePressEvent(event);
}

void EditorGroup::updateEmpty()
{
    const bool empty = m_tabBar->count() == 0;
    if (empty && !m_empty) {
        // Made on first need, after the event loop turn that fills a group
        // being restored: such a group never builds one.
        QTimer::singleShot(0, this, [this] {
            if (m_tabBar->count() != 0 || m_empty)
                return;
            m_empty = new WelcomeView(m_body);
            connect(m_empty, &WelcomeView::commandRequested, this, &EditorGroup::commandRequested);
            connect(m_empty, &WelcomeView::recentFileRequested, this, &EditorGroup::recentFileRequested);
            m_body->addWidget(m_empty);
            updateEmpty();
        });
    }
    m_body->setCurrentWidget(empty && m_empty ? static_cast<QWidget *>(m_empty) : m_tabs);
    // Like VS Code, an empty group shows only its welcome page, no tab strip.
    m_strip->setVisible(!empty);
    // QTabBar does not always re-announce its size when tabs change before
    // the window is shown, which left the layout's cached hint at zero height
    // and the tabs invisible.
    m_tabBar->updateGeometry();
}

} // namespace vn
