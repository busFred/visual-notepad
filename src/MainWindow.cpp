#include "MainWindow.h"

#include "Commands.h"
#include "EditorGroup.h"
#include "FigureLightbox.h"
#include "ItemTab.h"
#include "PlainText.h"
#include "PreferencesDialog.h"
#include "Session.h"
#include "Settings.h"
#include "Theme.h"
#include "TouchScrollArea.h"
#include "editor/FindBar.h"
#include "editor/TableSizePicker.h"
#include "editor/ReadControls.h"
#include "editor/TextView.h"
#include "layouts/LayoutMenu.h"
#include "markdown/BlockRenderer.h"
#include "markdown/Folding.h"
#include "markdown/MarkdownModel.h"
#include "markdown/VisualView.h"
#include "pack/Pack.h"
#include "pack/PackDocument.h"
#include "print/PrintDialog.h"
#include "vn_core_bridge/lib.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QDir>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QFormLayout>
#include <QFrame>
#include <QPointer>
#include <QSlider>
#include <QSpinBox>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QUrl>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QMenuBar>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPromise>
#include <QSizeGrip>
#include "EvenSplitter.h"
#include <QSplitter>
#include <QStatusBar>
#include <QThreadPool>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Repository>

#include <algorithm>
#include <utility>
#include <cmath>
#include <map>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <shlobj.h>
#endif

namespace vn {

namespace {

constexpr int outlineLineRole = Qt::UserRole;
constexpr int outlineLevelRole = Qt::UserRole + 1;
constexpr int outlineWidth = 200;
// How much of a long address the prompt before opening a website shows (the
// site is on a line of its own; the whole address is in the tooltip).
constexpr qsizetype linkPromptLength = 160;
// The window whose outline toggle is being written to the settings, so that
// the other windows leave their own outline as it is.
const MainWindow *outlineToggleOrigin = nullptr;
// Parsing the headings costs about 12 ms per MB. Past this many characters
// (a few ms) it runs off the GUI thread, so that a pause in typing does not
// freeze the window.
constexpr qsizetype outlineThreadChars = 256 * 1024;

// The headings of a Markdown text. Plain Rust and Qt value types only, so it
// also runs on a worker thread.
QList<OutlineHeading> copyHeadings(const rust::Vec<core::Heading> &headings)
{
    QList<OutlineHeading> result;
    result.reserve(qsizetype(headings.size()));
    for (const auto &heading : headings)
        result.append({heading.level, static_cast<int>(heading.line),
                       QString::fromUtf8(heading.text.data(), heading.text.size())});
    return result;
}

QList<OutlineHeading> parseHeadings(const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    return copyHeadings(core::outline(rust::Str(utf8.constData(), utf8.size())));
}

QString productName()
{
    return QStringLiteral("Visual Notepad");
}

// Size grip drawn as the dotted triangle from the mockup.
class DotGrip : public QSizeGrip
{
public:
    using QSizeGrip::QSizeGrip;

    QSize sizeHint() const override { return {16, 16}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        const QPoint origin(width() - 14, height() - 14);
        for (const QPoint &dot : {QPoint(9, 9), QPoint(5, 9), QPoint(1, 9), QPoint(9, 5), QPoint(5, 5), QPoint(9, 1)})
            painter.fillRect(QRect(origin + dot, QSize(2, 2)), theme::color(theme::Role::gripDots));
    }
};

// Status bar column: text with a divider on its left, as in Notepad. Cells
// with a click handler highlight on hover.
class StatusCell : public QLabel
{
public:
    explicit StatusCell(bool divider, QWidget *parent)
        : QLabel(parent)
        , m_divider(divider)
    {
        setContentsMargins(10, 0, 10, 0);
    }

    // The line on the left that parts it from the cell before (not on the first).
    void setDivider(bool divider)
    {
        if (m_divider == divider)
            return;
        m_divider = divider;
        update();
    }

    void setClickHandler(std::function<void()> handler)
    {
        m_handler = std::move(handler);
        setCursor(m_handler ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (m_hover && m_handler)
            QPainter(this).fillRect(rect(), theme::color(theme::Role::panelTitle));
        QLabel::paintEvent(event);
        if (m_divider) {
            QPainter painter(this);
            painter.fillRect(QRect(0, 0, 1, height()), theme::color(theme::Role::divider));
        }
    }

    void enterEvent(QEnterEvent *event) override
    {
        m_hover = true;
        update();
        QLabel::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        m_hover = false;
        update();
        QLabel::leaveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (m_handler && event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()))
            m_handler();
        else
            QLabel::mouseReleaseEvent(event);
    }

private:
    bool m_divider;
    bool m_hover = false;
    std::function<void()> m_handler;
};

// Status bar group of icon buttons, with a divider on its left like a
// StatusCell's when another group comes before it.
class StatusGroup : public QWidget
{
public:
    using QWidget::QWidget;

    void setDivider(bool divider)
    {
        if (m_divider == divider)
            return;
        m_divider = divider;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (m_divider)
            QPainter(this).fillRect(QRect(0, 0, 1, height()), theme::color(theme::Role::divider));
    }

private:
    bool m_divider = false;
};

// The read popup's glyphs, in the text colour: two columns, or a width
// between two bars.
class ReadBarIcon : public QWidget
{
public:
    enum class Kind { Columns, Width };

    ReadBarIcon(Kind kind, QWidget *parent)
        : QWidget(parent)
        , m_kind(kind)
    {
        setFixedSize(16, 16);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(theme::color(theme::Role::text), 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        if (m_kind == Kind::Columns) {
            painter.drawRoundedRect(QRectF(1.5, 2.5, 5.5, 11), 1, 1);
            painter.drawRoundedRect(QRectF(9, 2.5, 5.5, 11), 1, 1);
            return;
        }
        painter.drawLine(QPointF(2.5, 3.5), QPointF(2.5, 12.5));
        painter.drawLine(QPointF(13.5, 3.5), QPointF(13.5, 12.5));
        painter.drawLine(QPointF(2.5, 8), QPointF(13.5, 8));
        painter.drawPolyline(QPolygonF({QPointF(5, 5.7), QPointF(2.7, 8), QPointF(5, 10.3)}));
        painter.drawPolyline(QPolygonF({QPointF(11, 5.7), QPointF(13.3, 8), QPointF(11, 10.3)}));
    }

private:
    Kind m_kind;
};

// A status bar cell's popup: above the cell, right edges lined up, kept on
// the cell's screen.
void showAbove(QWidget *popup, QWidget *cell, QStatusBar *statusBar)
{
    // Its size as shown: the style sheet's padding applies at polish.
    popup->ensurePolished();
    popup->adjustSize();
    // The click may have changed the status text. Lay out the cells before
    // reading the anchor's position.
    statusBar->layout()->activate();
    QRect box(cell->mapToGlobal(QPoint(cell->width(), 0)) - QPoint(popup->width(), popup->height()), popup->size());
    if (const QScreen *screen = cell->screen()) {
        const QRect available = screen->availableGeometry();
        box.moveLeft(qBound(available.left(), box.left(), available.right() + 1 - box.width()));
        box.moveTop(qBound(available.top(), box.top(), available.bottom() + 1 - box.height()));
    }
    popup->move(box.topLeft());
    popup->show();
}

// Column controls use the same popup and slider styling as zoom.
class ReadPopup : public QFrame
{
public:
    ReadPopup(DocumentTab *tab, QWidget *parent) : QFrame(parent, Qt::Popup), m_tab(tab)
    {
        setObjectName(QStringLiteral("ReadPopup"));
        setAttribute(Qt::WA_DeleteOnClose);
        setAttribute(Qt::WA_StyledBackground);
        auto *layout = new QGridLayout(this);
        layout->setContentsMargins(12, 8, 12, 8);
        layout->setSpacing(8);
        auto *columns = new ReadBarIcon(ReadBarIcon::Kind::Columns, this);
        columns->setToolTip(tr("Columns"));
        layout->addWidget(columns, 0, 0);
        auto *width = new ReadBarIcon(ReadBarIcon::Kind::Width, this);
        width->setToolTip(tr("Characters per column"));
        layout->addWidget(width, 1, 0);
        const auto button = [this, layout](const QString &text, const char *name, int row, int column) {
            auto *b = new QToolButton(this);
            b->setObjectName(QStringLiteral("ZoomStep"));
            b->setProperty("readControl", QLatin1String(name));
            b->setText(text);
            b->setAutoRaise(true);
            b->setFocusPolicy(Qt::NoFocus);
            layout->addWidget(b, row, column);
            return b;
        };
        m_fewer = button(QStringLiteral("−"), "ReadFewerColumns", 0, 1);
        m_count = new QLabel(this);
        m_count->setObjectName(QStringLiteral("ReadColumnCount"));
        m_count->setAlignment(Qt::AlignCenter);
        layout->addWidget(m_count, 0, 2);
        m_more = button(QStringLiteral("+"), "ReadMoreColumns", 0, 3);
        m_fewer->setToolTip(tr("Fewer columns"));
        m_more->setToolTip(tr("More columns"));
        m_narrower = button(QStringLiteral("−"), "ReadNarrower", 1, 1);
        m_slider = new QSlider(Qt::Horizontal, this);
        m_slider->setObjectName(QStringLiteral("ReadCharsSlider"));
        m_slider->setRange(columns::minChars, columns::maxChars);
        m_slider->setSingleStep(5);
        m_slider->setPageStep(5);
        m_slider->setFixedWidth(92);
        m_slider->setFocusPolicy(Qt::NoFocus);
        m_slider->setToolTip(tr("Characters per column"));
        layout->addWidget(m_slider, 1, 2);
        m_wider = button(QStringLiteral("+"), "ReadWider", 1, 3);
        m_narrower->setToolTip(tr("Fewer characters per column"));
        m_wider->setToolTip(tr("More characters per column"));
        m_value = new QLabel(this);
        m_value->setObjectName(QStringLiteral("ReadCharsValue"));
        m_value->ensurePolished();
        m_value->setFixedWidth(m_value->fontMetrics().horizontalAdvance(QStringLiteral("100")));
        m_value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        layout->addWidget(m_value, 1, 4);
        // What typing past the last column does, for this tab. (Not where
        // there is no typing: View Only.)
        if (!tab->isReadOnly()) {
            auto *title = new QLabel(tr("When typing passes the last column"), this);
            layout->addWidget(title, 2, 0, 1, 5);
            auto *choices = new QVBoxLayout;
            choices->setSpacing(2);
            for (const DocumentTab::CaretMoveChoice &choice : DocumentTab::caretMoveChoices()) {
                auto *b = new QToolButton(this);
                b->setObjectName(QStringLiteral("ZoomStep"));
                b->setProperty("readControl", QLatin1String("ReadCaretMove"));
                b->setProperty("caretMove", choice.key);
                b->setText(choice.text);
                b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
                b->setIconSize({12, 12});
                b->setAutoRaise(true);
                b->setCheckable(true);
                b->setFocusPolicy(Qt::NoFocus);
                b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
                choices->addWidget(b);
                m_moves.append({b, choice.move});
                connect(b, &QToolButton::clicked, this, [this, move = choice.move] {
                    m_tab->setCaretMove(move);
                    refresh();
                });
            }
            layout->addLayout(choices, 3, 0, 1, 5);
        }
        // One fewer than shown, not than asked for: with more asked than fit,
        // one fewer than asked would change nothing on screen. (Never 0,
        // which would mean "as many as fit" again.)
        connect(m_fewer, &QToolButton::clicked, this, [this] {
            m_tab->setReadColumns(qMax(1, m_tab->columnsShownCount() - 1));
            refresh();
        });
        connect(m_more, &QToolButton::clicked, this, [this] {
            m_tab->setReadColumns(m_tab->columnsShownCount() + 1);
            refresh();
        });
        connect(m_narrower, &QToolButton::clicked, this, [this] { m_slider->setValue(m_slider->value() - 5); });
        connect(m_wider, &QToolButton::clicked, this, [this] { m_slider->setValue(m_slider->value() + 5); });
        connect(m_slider, &QSlider::valueChanged, this, [this](int value) {
            m_tab->setReadChars(value);
            refresh();
        });
        connect(tab, &QObject::destroyed, this, &QWidget::close);
        connect(tab, &DocumentTab::readStateChanged, this, [this] {
            if (!m_tab->showsColumns())
                close();
            else
                refresh();
        });
        refresh();
        adjustSize();
    }

private:
    void refresh()
    {
        const int shown = m_tab->columnsShownCount();
        m_count->setText(QString::number(shown));
        m_fewer->setEnabled(shown > 1);
        m_more->setEnabled(shown < m_tab->columnsFit());
        const auto [chars, maxChars] = m_tab->columnsChars();
        const QSignalBlocker blocker(m_slider);
        m_slider->setMaximum(maxChars);
        m_slider->setValue(chars);
        m_value->setText(QString::number(chars));
        m_narrower->setEnabled(chars > columns::minChars);
        m_wider->setEnabled(chars < maxChars);
        // The chosen one has a check mark, as in a menu.
        const QPixmap none = [] {
            QPixmap pixmap(12, 12);
            pixmap.fill(Qt::transparent);
            return pixmap;
        }();
        for (const auto &[button, move] : std::as_const(m_moves)) {
            const bool on = m_tab->caretMove() == move;
            button->setChecked(on);
            button->setIcon(on ? QIcon(QStringLiteral(":/vn/icons/check.svg")) : QIcon(none));
        }
    }
    DocumentTab *m_tab;
    QList<std::pair<QToolButton *, md::CaretMove>> m_moves;
    QToolButton *m_fewer, *m_more, *m_narrower, *m_wider;
    QLabel *m_count, *m_value;
    QSlider *m_slider;
};

// What the zoom cell opens: the half's name (in a split), − / slider / +
// and the value. The slider is logarithmic, like the image viewer's, so every
// step is the same relative change, and snaps to whole zoom steps.
class ZoomPopup : public QFrame
{
public:
    // `half` names the half being zoomed; empty when there is only one.
    ZoomPopup(DocumentTab *tab, const QString &half, QWidget *parent)
        : QFrame(parent, Qt::Popup)
        , m_tab(tab)
    {
        setObjectName(QStringLiteral("ZoomPopup"));
        setAttribute(Qt::WA_DeleteOnClose);
        setAttribute(Qt::WA_StyledBackground);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(12, 8, 12, 8);
        layout->setSpacing(8);
        if (!half.isEmpty()) {
            auto *name = new QLabel(half, this);
            name->setObjectName(QStringLiteral("ZoomHalf"));
            layout->addWidget(name);
            layout->addSpacing(4);
        }
        const auto button = [&](const QString &text, int steps) {
            auto *b = new QToolButton(this);
            b->setObjectName(QStringLiteral("ZoomStep"));
            b->setText(text);
            b->setAutoRaise(true);
            b->setFocusPolicy(Qt::NoFocus);
            layout->addWidget(b);
            connect(b, &QToolButton::clicked, this, [this, steps] { m_tab->zoomBy(steps); });
        };
        button(QStringLiteral("\u2212"), -1);
        m_slider = new QSlider(Qt::Horizontal, this);
        m_slider->setRange(0, sliderSteps);
        m_slider->setFixedWidth(120);
        m_slider->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(m_slider);
        connect(m_slider, &QSlider::valueChanged, this, [this](int position) {
            m_tab->setZoom(percentAt(position));
            // Snap the handle even when the zoom stayed where it was.
            refresh();
        });
        button(QStringLiteral("+"), 1);
        m_value = new QLabel(this);
        m_value->setObjectName(QStringLiteral("ZoomValue"));
        m_value->setMinimumWidth(m_value->fontMetrics().horizontalAdvance(QStringLiteral("500%")));
        m_value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        layout->addWidget(m_value);
        connect(tab, &DocumentTab::zoomChanged, this, [this] { refresh(); });
        refresh();
        adjustSize();
    }

    // Slider position of a zoom, and the zoom (a whole step) of a position.
    static int positionOf(int percent)
    {
        return qRound(std::log(double(percent) / DocumentTab::minZoom)
                      / std::log(double(DocumentTab::maxZoom) / DocumentTab::minZoom) * sliderSteps);
    }

    static int percentAt(int position)
    {
        const double percent = DocumentTab::minZoom
                               * std::pow(double(DocumentTab::maxZoom) / DocumentTab::minZoom,
                                          double(position) / sliderSteps);
        return qBound(DocumentTab::minZoom, qRound(percent / DocumentTab::zoomStep) * DocumentTab::zoomStep,
                      DocumentTab::maxZoom);
    }

private:
    static constexpr int sliderSteps = 1000;

    void refresh()
    {
        // Follow the zoom without echoing it back through the slider; the
        // handle lands on the step it snapped to.
        const QSignalBlocker block(m_slider);
        m_slider->setValue(positionOf(m_tab->zoom()));
        m_value->setText(QStringLiteral("%1%").arg(m_tab->zoom()));
    }

    QPointer<DocumentTab> m_tab;
    QSlider *m_slider;
    QLabel *m_value;
};

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_root(new EvenSplitter(Qt::Horizontal, this))
    , m_statusTimer(new QTimer(this))
    , m_outlineTimer(new QTimer(this))
    , m_outlineWatcher(new QFutureWatcher<OutlineSnapshot>(this))
{
    setWindowTitle(productName());
    resize(1100, 720);
    setAcceptDrops(true);

    m_root->setHandleWidth(1);
    m_root->setChildrenCollapsible(false);
    setCentralWidget(m_root);
    // Focus anywhere in a group makes it the active one.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        // Focus handed on by a tab being taken out says nothing.
        if (m_removingTab)
            return;
        for (EditorGroup *group : groups()) {
            if (now && group->isAncestorOf(now)) {
                activateGroup(group);
                return;
            }
        }
    });

    m_autoSaveMode = Settings::instance().text(key::autoSave);
    m_statusTimer->setSingleShot(true);
    m_statusTimer->setInterval(0);
    connect(m_statusTimer, &QTimer::timeout, this, &MainWindow::updateStatus);
    m_outlineTimer->setSingleShot(true);
    m_outlineTimer->setInterval(250);
    connect(m_outlineTimer, &QTimer::timeout, this, &MainWindow::updateOutline);
    connect(m_outlineWatcher, &QFutureWatcher<OutlineSnapshot>::finished, this, &MainWindow::finishOutlineJob);

    createActions();
    createOutline();
    createMenus();
    createStatusBar();
    // The groups' strip buttons use the actions, so groups come after them.
    EditorGroup *first = createGroup();
    m_root->addWidget(first);
    activateGroup(first);
    statusBar()->setVisible(m_statusBarAction->isChecked());
    onCurrentTabChanged();
    SessionManager::instance().registerWindow(this);
}

MainWindow::~MainWindow()
{
    // Stop the loads: no tab will come, and a worker must not outlive its file.
    // A file another window restores too (restoreLater()) loads on for it.
    for (const auto &entry : std::as_const(m_pendingOpens)) {
        if (entry->file.use_count() == 1)
            entry->file->cancelLoad();
    }
    m_pendingOpens.clear();
    SessionManager::instance().unregisterWindow(this);
    // Nor does the focus, which a message open over the window, or the text,
    // gives up as it is deleted: there is no group to look for by then.
    disconnect(qApp, &QApplication::focusChanged, this, nullptr);
    // Child widgets are destroyed after this destructor; stop them signalling
    // back into a half-destroyed window (e.g. a tab bar's currentChanged).
    const auto children = findChildren<QObject *>();
    for (QObject *child : children)
        child->disconnect(this);
}

QAction *MainWindow::makeAction(const QString &id)
{
    const Command *cmd = command(id);
    Q_ASSERT(cmd);
    auto *action = new QAction(cmd->menuText, this);
    action->setShortcuts(shortcutsFor(id));
    action->setShortcutContext(Qt::WindowShortcut);
    action->setIconVisibleInMenu(false);
    addAction(action); // Keeps shortcuts working while the menu bar is hidden.
    m_actions.insert(id, action);
    // Its shortcut, stopped before a checkable one toggles (lightboxTakes).
    action->installEventFilter(this);
    return action;
}

QAction *MainWindow::makeAction(const QString &id, std::function<void()> slot)
{
    QAction *action = makeAction(id);
    connect(action, &QAction::triggered, this, [this, id, slot = std::move(slot)] {
        if (!lightboxTakes(id))
            slot();
    });
    return action;
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Shortcut && lightbox()) {
        if (auto *action = qobject_cast<QAction *>(watched)) {
            const QString id = m_actions.key(action);
            if (!id.isEmpty() && lightboxTakes(id))
                return true;
        }
    }
    if (watched == statusBar()
        && (event->type() == QEvent::Resize || event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
        fitStatusBar();
    return QMainWindow::eventFilter(watched, event);
}

bool MainWindow::lightboxTakes(const QString &id)
{
    FigureLightbox *box = lightbox();
    if (!box)
        return false;
    // These act on the figure (zoom(), the two New Window commands) or on
    // the window as a whole.
    static const QStringList theFigures{
        QStringLiteral("view.zoomIn"),          QStringLiteral("view.zoomOut"),       QStringLiteral("view.zoomReset"),
        QStringLiteral("view.moveToNewWindow"), QStringLiteral("view.copyToNewWindow"), QStringLiteral("view.fullScreen"),
        QStringLiteral("file.closeWindow"),     QStringLiteral("file.quit"),
    };
    if (theFigures.contains(id))
        return false;
    if (id == QLatin1String("file.closeTab"))
        box->dismiss();
    return true;
}

QAction *MainWindow::action(const QString &id) const
{
    return m_actions.value(id);
}

void MainWindow::createActions()
{
    // Calls a TextView slot on the current tab's editor.
    const auto onEditor = [this](void (TextView::*slot)()) {
        return [this, slot] {
            if (auto *tab = currentTab())
                (tab->editor()->*slot)();
        };
    };
    const auto onTab = [this](void (DocumentTab::*slot)()) {
        return [this, slot] {
            if (auto *tab = currentTab())
                (tab->*slot)();
        };
    };

    makeAction(QStringLiteral("file.new"), [this] { newFile(); });
    makeAction(QStringLiteral("file.newWindow"), [] {
        auto *window = new MainWindow;
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->newFile();
        window->show();
    });
    makeAction(QStringLiteral("file.open"), [this] { openWithDialog(); });
    makeAction(QStringLiteral("file.save"), [this] {
        if (auto *tab = currentTab(); tab && !tab->file()->saveInBackground(tab))
            save(tab);
    });
    makeAction(QStringLiteral("file.saveAs"), [this] {
        if (auto *tab = currentTab())
            saveAs(tab);
    });
    makeAction(QStringLiteral("file.pack"), [this] {
        if (auto *tab = currentTab())
            packDocument(tab);
    })->setEnabled(false);
    makeAction(QStringLiteral("file.print"), [this] {
        if (auto *tab = currentTab())
            print(tab);
    })->setEnabled(false);
    makeAction(QStringLiteral("file.closeTab"), [this] { closeTab(m_activeGroup, m_activeGroup->currentIndex()); });
    makeAction(QStringLiteral("file.closeWindow"), [this] { close(); });
    makeAction(QStringLiteral("file.quit"), [] { SessionManager::instance().quit(); });

    makeAction(QStringLiteral("edit.undo"), onEditor(&TextView::undo));
    makeAction(QStringLiteral("edit.redo"), onEditor(&TextView::redo));
    makeAction(QStringLiteral("edit.cut"), onEditor(&TextView::cut));
    makeAction(QStringLiteral("edit.copy"), onEditor(&TextView::copy));
    makeAction(QStringLiteral("edit.paste"), onEditor(&TextView::paste));
    makeAction(QStringLiteral("edit.find"), [this] {
        if (auto *tab = currentTab())
            tab->showFind(false);
    });
    makeAction(QStringLiteral("edit.replace"), [this] {
        if (auto *tab = currentTab())
            tab->showFind(true);
    });
    makeAction(QStringLiteral("edit.findNext"), [this] {
        if (auto *tab = currentTab())
            tab->findBar()->findNext();
    });
    makeAction(QStringLiteral("edit.findPrevious"), [this] {
        if (auto *tab = currentTab())
            tab->findBar()->findPrevious();
    });
    makeAction(QStringLiteral("edit.findNextSelection"), [this] {
        if (auto *tab = currentTab())
            tab->findBar()->findSelection(true);
    });
    makeAction(QStringLiteral("edit.findPreviousSelection"), [this] {
        if (auto *tab = currentTab())
            tab->findBar()->findSelection(false);
    });
    makeAction(QStringLiteral("edit.goToLine"), [this] { goToLine(); });
    makeAction(QStringLiteral("edit.toggleComment"), onEditor(&TextView::toggleLineComment));
    makeAction(QStringLiteral("edit.indentLines"), onEditor(&TextView::indent));
    makeAction(QStringLiteral("edit.outdentLines"), onEditor(&TextView::outdent));
    makeAction(QStringLiteral("edit.trimTrailingWhitespace"), onEditor(&TextView::trimTrailingWhitespace));
    makeAction(QStringLiteral("edit.format"), onTab(&DocumentTab::formatDocument))->setEnabled(false);
    makeAction(QStringLiteral("edit.preferences"), [this] { showPreferences(QString()); });

    makeAction(QStringLiteral("selection.selectAll"), onEditor(&TextView::selectAll));
    makeAction(QStringLiteral("selection.expand"), onEditor(&TextView::expandSelection));
    makeAction(QStringLiteral("selection.shrink"), onEditor(&TextView::shrinkSelection));
    makeAction(QStringLiteral("selection.addCursorAbove"), onEditor(&TextView::addCursorAbove));
    makeAction(QStringLiteral("selection.addCursorBelow"), onEditor(&TextView::addCursorBelow));
    makeAction(QStringLiteral("selection.addNextOccurrence"), onEditor(&TextView::addNextOccurrence));
    makeAction(QStringLiteral("selection.selectAllOccurrences"), onEditor(&TextView::selectAllOccurrences));
    makeAction(QStringLiteral("selection.addCursorsToLineEnds"), onEditor(&TextView::addCursorsToLineEnds));
    makeAction(QStringLiteral("selection.moveLastToNextMatch"), onEditor(&TextView::moveLastSelectionToNextMatch));
    makeAction(QStringLiteral("selection.expandLine"), onEditor(&TextView::expandLineSelection));
    makeAction(QStringLiteral("selection.cursorUndo"), onEditor(&TextView::cursorUndo));
    makeAction(QStringLiteral("selection.cursorRedo"), onEditor(&TextView::cursorRedo));
    makeAction(QStringLiteral("selection.copyLineUp"), onEditor(&TextView::copyLinesUp));
    makeAction(QStringLiteral("selection.copyLineDown"), onEditor(&TextView::copyLinesDown));
    makeAction(QStringLiteral("selection.moveLineUp"), onEditor(&TextView::moveLinesUp));
    makeAction(QStringLiteral("selection.moveLineDown"), onEditor(&TextView::moveLinesDown));
    makeAction(QStringLiteral("selection.deleteLine"), onEditor(&TextView::deleteLines));
    Q_UNUSED(onTab);

    // View toggles mirror settings, so every window stays in step.
    const auto bindSetting = [this](const QString &id, const char *settingKey) {
        QAction *a = makeAction(id);
        a->setCheckable(true);
        a->setChecked(Settings::instance().flag(settingKey));
        connect(a, &QAction::triggered, this,
                [settingKey](bool on) { Settings::instance().setValue(settingKey, on); });
        return a;
    };
    // The outline is shown or hidden per window; the setting only remembers
    // the last choice for new windows (see setOutlineShown).
    m_outlineAction = makeAction(QStringLiteral("view.outline"));
    m_outlineAction->setCheckable(true);
    m_outlineAction->setChecked(Settings::instance().flag(key::outline));
    connect(m_outlineAction, &QAction::triggered, this, &MainWindow::setOutlineShown);
    m_wrapAction = bindSetting(QStringLiteral("view.wordWrap"), key::wordWrap);
    // Per tab (the session keeps it): the current tab's view, where it has a choice.
    m_columnsAction = makeAction(QStringLiteral("view.columns"));
    m_columnsAction->setCheckable(true);
    connect(m_columnsAction, &QAction::triggered, this, [this](bool on) {
        if (DocumentTab *tab = currentTab())
            tab->setColumns(on);
        updateStatus();
    });
    m_statusBarAction = bindSetting(QStringLiteral("view.statusBar"), key::statusBar);

    // The tooltips are the status bar buttons' (see createStatusBar).
    m_modeGroup = new QActionGroup(this);
    const auto addMode = [this](const QString &id, const char *icon, const char *tip, DocumentTab::ViewMode mode,
                                bool locked) {
        QAction *a = makeAction(id, [this, mode, locked] { setViewMode(mode, locked); });
        a->setIcon(QIcon(QStringLiteral(":/vn/icons/%1.svg").arg(QLatin1String(icon))));
        // With its shortcut, if any (they can be changed: kept up to date).
        const auto showTip = [a, tip] {
            const QString keys = a->shortcut().toString(QKeySequence::NativeText);
            a->setToolTip(keys.isEmpty() ? tr(tip) : tr("%1 (%2)").arg(tr(tip), keys));
        };
        showTip();
        connect(a, &QAction::changed, a, showTip);
        a->setCheckable(true);
        m_modeGroup->addAction(a);
        return a;
    };
    m_modeSource = addMode(QStringLiteral("view.modeSource"), "source", QT_TR_NOOP("Source"),
                           DocumentTab::ViewMode::Source, false);
    m_modeSourceVisual = addMode(QStringLiteral("view.modeSplit"), "source-visual", QT_TR_NOOP("Source / Visual"),
                                 DocumentTab::ViewMode::SourceVisual, false);
    m_modeVisual = addMode(QStringLiteral("view.modeVisual"), "visual", QT_TR_NOOP("Visual Editor"),
                           DocumentTab::ViewMode::Visual, false);
    m_modeViewOnly = addMode(QStringLiteral("view.modeViewOnly"), "view-only", QT_TR_NOOP("View Only"),
                             DocumentTab::ViewMode::Visual, true);

    // workbench.editor.openSideBySideDirection's default, "right".
    m_splitAction = makeAction(QStringLiteral("view.splitEditor"), [this] { splitEditor(SplitDirection::Right); });
    m_splitAction->setIcon(QIcon(QStringLiteral(":/vn/icons/split-editor.svg")));
    makeAction(QStringLiteral("view.splitEditorUp"), [this] { splitEditor(SplitDirection::Up); });
    makeAction(QStringLiteral("view.splitEditorDown"), [this] { splitEditor(SplitDirection::Down); });
    makeAction(QStringLiteral("view.splitEditorLeft"), [this] { splitEditor(SplitDirection::Left); });
    makeAction(QStringLiteral("view.splitEditorRight"), [this] { splitEditor(SplitDirection::Right); });
    makeAction(QStringLiteral("view.focusNextGroup"), [this] { focusNextGroup(1); });
    makeAction(QStringLiteral("view.focusPreviousGroup"), [this] { focusNextGroup(-1); });
    makeAction(QStringLiteral("view.moveToNewWindow"), [this] {
        if (lightbox()) {
            lightboxToWindow();
            return;
        }
        if (!m_activeGroup)
            return;
        if (auto *item = qobject_cast<ItemTab *>(m_activeGroup->currentPage()))
            moveItemToNewWindow(item);
        else
            moveTabsToNewWindow(m_activeGroup->selectedTabs());
    });
    makeAction(QStringLiteral("view.copyToNewWindow"), [this] {
        // A floating figure is shown once: it moves.
        if (lightbox()) {
            lightboxToWindow();
            return;
        }
        if (m_activeGroup)
            moveTabsToNewWindow(m_activeGroup->selectedTabs(), std::nullopt, false, true);
    });
    makeAction(QStringLiteral("edit.changeLanguage"), [this] { showLanguageMenu(); });
    // Collapsing works on the rendered view, so these need Markdown shown
    // rendered (see updateModeControls).
    makeAction(QStringLiteral("view.collapseAll"), [this] {
        if (auto *tab = currentTab(); tab && tab->visualView())
            tab->visualView()->collapseAllBlocks();
    })->setEnabled(false);
    makeAction(QStringLiteral("view.expandAll"), [this] {
        if (auto *tab = currentTab(); tab && tab->visualView())
            tab->visualView()->expandAll();
    })->setEnabled(false);
    makeAction(QStringLiteral("view.scrollPageUp"), [this] {
        if (auto *tab = currentTab())
            tab->editor()->scrollPage(false);
    });
    makeAction(QStringLiteral("view.scrollPageDown"), [this] {
        if (auto *tab = currentTab())
            tab->editor()->scrollPage(true);
    });
    // Markdown formatting; enabled for Markdown documents only.
    using Format = TextView::MarkdownFormat;
    static const QList<std::pair<const char *, Format>> formats{
        {"format.bold", Format::Bold}, {"format.italic", Format::Italic},
        {"format.underline", Format::Underline}, {"format.strikethrough", Format::Strikethrough},
        {"format.inlineCode", Format::InlineCode}, {"format.heading1", Format::Heading1},
        {"format.heading2", Format::Heading2}, {"format.heading3", Format::Heading3},
        {"format.heading4", Format::Heading4}, {"format.heading5", Format::Heading5},
        {"format.heading6", Format::Heading6}, {"format.headingUp", Format::HeadingUp},
        {"format.headingDown", Format::HeadingDown}, {"format.quote", Format::Quote},
        {"format.note", Format::Note},
        {"format.orderedList", Format::OrderedList}, {"format.bulletList", Format::BulletList},
        {"format.taskList", Format::TaskList}, {"format.link", Format::Link},
        {"format.codeBlock", Format::CodeBlock}};
    for (const auto &[id, format] : formats) {
        makeAction(QLatin1String(id), [this, format = format] {
            if (auto *tab = currentTab(); tab && tab->isMarkdown())
                tab->editor()->formatMarkdown(format);
        })->setEnabled(false);
    }
    // Pipe tables. Always enabled for Markdown (their shortcuts must work);
    // the Table menu greys out what does not apply while it is open.
    using TableOp = md::TableOp;
    static const QList<std::pair<const char *, TableOp>> tableOps{
        {"table.rowAbove", TableOp::RowAbove}, {"table.rowBelow", TableOp::RowBelow},
        {"table.columnLeft", TableOp::ColumnLeft}, {"table.columnRight", TableOp::ColumnRight},
        {"table.deleteRow", TableOp::DeleteRow}, {"table.deleteColumn", TableOp::DeleteColumn},
        {"table.deleteTable", TableOp::DeleteTable}, {"table.moveRowUp", TableOp::MoveRowUp},
        {"table.moveRowDown", TableOp::MoveRowDown}, {"table.moveColumnLeft", TableOp::MoveColumnLeft},
        {"table.moveColumnRight", TableOp::MoveColumnRight}, {"table.alignNone", TableOp::AlignNone},
        {"table.alignLeft", TableOp::AlignLeft}, {"table.alignCenter", TableOp::AlignCenter},
        {"table.alignRight", TableOp::AlignRight}, {"table.sortAscending", TableOp::SortAscending},
        {"table.sortDescending", TableOp::SortDescending}, {"table.transpose", TableOp::Transpose},
        {"table.realign", TableOp::Realign}, {"table.toHtml", TableOp::ToHtml},
        {"table.toPipe", TableOp::ToPipe}};
    for (const auto &[id, op] : tableOps) {
        makeAction(QLatin1String(id), [this, op = op] {
            if (auto *tab = currentTab(); tab && tab->isMarkdown())
                tab->editor()->editTable(op);
        })->setEnabled(false);
    }
    makeAction(QStringLiteral("table.insert"), [this] { insertTable(); })->setEnabled(false);
    makeAction(QStringLiteral("view.zoomIn"), [this] { zoom(1); });
    makeAction(QStringLiteral("view.zoomOut"), [this] { zoom(-1); });
    makeAction(QStringLiteral("view.zoomReset"), [this] { zoom(0); });
    makeAction(QStringLiteral("view.fullScreen"), [this] { setWindowState(windowState() ^ Qt::WindowFullScreen); });

    makeAction(QStringLiteral("help.shortcuts"), [this] { showPreferences(QStringLiteral("shortcuts")); });
    makeAction(QStringLiteral("help.about"), [this] {
        QMessageBox::about(this, tr("About Visual Notepad"),
                           tr("Visual Notepad %1").arg(QApplication::applicationVersion()));
    });

    connect(&Settings::instance(), &Settings::changed, this, &MainWindow::onSettingChanged);

    // The picture cache is shared by all windows: set it up once, before the
    // first render, and follow the setting from then on.
    static const bool pictureCacheBound = [] {
        const auto apply = [] {
            RenderedBlock::setDecodedPictureLimitKiB(Settings::instance().number(key::pictureCacheMiB) * 1024);
        };
        apply();
        QObject::connect(&Settings::instance(), &Settings::changed, qApp, [apply](const QString &changedKey) {
            if (changedKey == QLatin1String(key::pictureCacheMiB))
                apply();
        });
        return true;
    }();
    Q_UNUSED(pictureCacheBound)
}

void MainWindow::createMenus()
{
    // Keep the menu bar inside the window on every desktop rather than a
    // global/dbus menu.
    menuBar()->setNativeMenuBar(false);
    const auto add = [this](QMenu *menu, std::initializer_list<const char *> ids) {
        for (const char *id : ids) {
            if (qstrcmp(id, "-") == 0)
                menu->addSeparator();
            else
                menu->addAction(action(QLatin1String(id)));
        }
    };

    const QStringList menus = menuTitles();
    QMenu *file = menuBar()->addMenu(menus.at(0));
    add(file, {"file.new", "file.newWindow", "file.open"});
    m_recentMenu = file->addMenu(tr("Open &Recent"));
    add(file, {"-", "file.save", "file.saveAs", "file.pack", "-", "file.print", "-", "file.closeTab", "file.closeWindow", "-", "file.quit"});
    connect(m_recentMenu, &QMenu::aboutToShow, this, &MainWindow::fillRecentMenu);
    m_recentMenu->menuAction()->setVisible(Settings::instance().flag(key::rememberRecent));

    QMenu *edit = menuBar()->addMenu(menus.at(1));
    add(edit, {"edit.undo", "edit.redo", "-", "edit.cut", "edit.copy", "edit.paste", "-", "edit.find", "edit.replace",
               "edit.findNext", "edit.findPrevious", "edit.findNextSelection", "edit.findPreviousSelection", "edit.goToLine",
               "-", "edit.toggleComment", "edit.indentLines", "edit.outdentLines", "edit.trimTrailingWhitespace",
               "edit.format", "-",
               "edit.preferences"});

    QMenu *selection = menuBar()->addMenu(menus.at(2));
    add(selection, {"selection.selectAll", "selection.expand", "selection.shrink", "-", "selection.addCursorAbove",
                    "selection.addCursorBelow", "selection.addCursorsToLineEnds", "selection.addNextOccurrence",
                    "selection.moveLastToNextMatch", "selection.selectAllOccurrences", "-", "selection.expandLine",
                    "selection.cursorUndo", "selection.cursorRedo", "-",
                    "selection.copyLineUp", "selection.copyLineDown", "selection.moveLineUp",
                    "selection.moveLineDown", "selection.deleteLine"});

    QMenu *format = menuBar()->addMenu(menus.at(3));
    add(format, {"format.bold", "format.italic", "format.underline", "format.strikethrough", "format.inlineCode", "-",
                 "format.heading1", "format.heading2", "format.heading3", "format.heading4", "format.heading5",
                 "format.heading6", "format.headingUp", "format.headingDown", "-", "format.quote", "format.note",
                 "format.orderedList", "format.bulletList", "format.taskList", "-", "format.link",
                 "format.codeBlock"});
    format->addSeparator();
    QMenu *table = format->addMenu(tr("T&able"));
    m_insertTableMenu = addInsertTableMenu(table, [this](int rows, int columns) {
        DocumentTab *tab = currentTab();
        if (tab && tab->isMarkdown() && !tab->editor()->isReadOnly())
            tab->editor()->insertTable(rows, columns);
    }, action(QStringLiteral("table.insert")));
    add(table, {"-", "table.rowAbove", "table.rowBelow", "table.columnLeft", "table.columnRight", "-",
                "table.deleteRow", "table.deleteColumn", "table.deleteTable", "-", "table.moveRowUp",
                "table.moveRowDown", "table.moveColumnLeft", "table.moveColumnRight", "-"});
    QMenu *align = table->addMenu(tr("A&lign Column"));
    add(align, {"table.alignNone", "table.alignLeft", "table.alignCenter", "table.alignRight"});
    add(table, {"table.sortAscending", "table.sortDescending", "table.transpose", "table.realign", "-",
                "table.toHtml", "table.toPipe"});
    connect(table, &QMenu::aboutToShow, this, &MainWindow::updateTableActions);
    connect(table, &QMenu::aboutToHide, this, [this] {
        // Shortcuts need the actions enabled again (while Markdown is shown).
        const DocumentTab *tab = currentTab();
        const bool markdown = tab && tab->isMarkdown();
        for (auto it = m_actions.cbegin(); it != m_actions.cend(); ++it) {
            if (it.key().startsWith(QLatin1String("table.")))
                it.value()->setEnabled(markdown);
        }
    });

    QMenu *view = menuBar()->addMenu(menus.at(4));
    add(view, {"view.outline", "-", "view.modeSource", "view.modeSplit", "view.modeVisual", "view.modeViewOnly", "-", "view.splitEditor",
               "view.splitEditorUp", "view.splitEditorDown", "view.splitEditorLeft", "view.splitEditorRight",
               "view.focusNextGroup", "view.focusPreviousGroup", "view.moveToNewWindow", "view.copyToNewWindow", "-", "view.collapseAll", "view.expandAll", "view.wordWrap", "view.columns"});
    m_layoutMenu = view->addMenu(tr("Reading Layout"));
    connect(m_layoutMenu, &QMenu::aboutToShow, this, [this] { fillLayoutMenu(m_layoutMenu, currentTab(), this); });
    add(view, {"view.statusBar", "edit.changeLanguage", "-", "view.zoomIn", "view.zoomOut", "view.zoomReset", "view.fullScreen"});

    QMenu *help = menuBar()->addMenu(menus.at(5));
    add(help, {"help.shortcuts", "-", "help.about"});
}

void MainWindow::createSplitButton(EditorGroup *group)
{
    // Every group has its own, like VS Code's editor title actions: it splits
    // that group, not whichever is active.
    auto *split = new QToolButton(group);
    split->setObjectName(QStringLiteral("IconButton"));
    split->setIcon(m_splitAction->icon());
    split->setFixedSize(24, 24);
    split->setIconSize({16, 16});
    split->setToolTip(tr("Split Editor (%1)").arg(m_splitAction->shortcut().toString(QKeySequence::NativeText)));
    connect(split, &QToolButton::clicked, this, [this, group] {
        activateGroup(group);
        splitEditor(SplitDirection::Right);
    });
    group->addAction(split);
}

QAction *MainWindow::modeAction(const DocumentTab *tab) const
{
    switch (tab->viewMode()) {
    case DocumentTab::ViewMode::SourceVisual:
        return m_modeSourceVisual;
    case DocumentTab::ViewMode::Visual:
        return tab->isVisualLocked() ? m_modeViewOnly : m_modeVisual;
    case DocumentTab::ViewMode::Source:
        break;
    }
    return m_modeSource;
}

void MainWindow::setHoldLoads(bool hold)
{
    if (m_holdLoads == hold)
        return;
    m_holdLoads = hold;
    if (hold)
        return;
    for (EditorGroup *group : groups()) {
        if (DocumentTab *current = group->currentTab())
            current->ensureLoaded();
    }
    onCurrentTabChanged();
}

void MainWindow::wireGroup(EditorGroup *group)
{
    connect(group, &EditorGroup::currentChanged, this, [this, group] {
        // A tab restored without its text (a session of many files) is read
        // when it comes to show.
        if (DocumentTab *current = group->currentTab(); current && !m_holdLoads)
            current->ensureLoaded();
        if (group == m_activeGroup)
            onCurrentTabChanged();
    });
    connect(group, &EditorGroup::tabCloseRequested, this, [this, group](int index) { closeTab(group, index); });
    connect(group, &EditorGroup::commandRequested, this, [this, group](const QString &id) {
        activateGroup(group);
        if (QAction *a = action(id))
            a->trigger();
    });
    connect(group, &EditorGroup::recentFileRequested, this, [this, group](const QString &path) {
        activateGroup(group);
        openFile(path);
    });
    connect(group, &EditorGroup::tabContextMenuRequested, this,
            [this, group](int index, const QPoint &pos) { showTabContextMenu(group, index, pos); });
    connect(group, &EditorGroup::newTabRequested, this, [this, group] {
        activateGroup(group);
        newFile();
    });
    connect(group, &EditorGroup::activated, this, [this, group] { activateGroup(group); });
    connect(group, &EditorGroup::tabsDropped, this,
            [this, group](const QList<DocumentTab *> &tabs, int index, SplitDirection split, bool copy) {
                dropTabs(tabs, group, index, split, copy);
            });
    connect(group, &EditorGroup::tabsDroppedOutside, this,
            [this](const QList<DocumentTab *> &tabs, const QPoint &pos, bool copy) {
                moveTabsToNewWindow(tabs, pos, !copy, copy);
            });
    connect(group, &EditorGroup::itemDropped, this, [this, group](QWidget *page, int index, SplitDirection split) {
        auto *item = qobject_cast<ItemTab *>(page);
        auto *source = item ? qobject_cast<MainWindow *>(item->window()) : nullptr;
        EditorGroup *from = source ? source->groupOfPage(item) : nullptr;
        if (!from)
            return;
        // As for documents: onto its own group's body nothing happens.
        if (split == SplitDirection::None && index < 0 && from == group)
            return;
        receiveItem(item, split == SplitDirection::None ? group : addGroup(group, split), index);
    });
    connect(group, &EditorGroup::itemDroppedOutside, this, [this](QWidget *page, const QPoint &pos) {
        if (auto *item = qobject_cast<ItemTab *>(page))
            moveItemToNewWindow(item, pos);
    });
}

void MainWindow::createOutline()
{
    m_outline = new QTreeWidget(this);
    touch::enableKineticScrolling(m_outline);
    m_outline->setHeaderHidden(true);
    m_outline->setIndentation(14);
    connect(m_outline, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item) {
        if (auto *tab = currentTab())
            tab->goToLine(item->data(0, outlineLineRole).toInt());
    });
    connect(m_outline, &QTreeWidget::itemClicked, m_outline, &QTreeWidget::itemActivated);
    connect(m_outline, &QTreeWidget::itemCollapsed, this, [this] { m_outlineCollapsed = true; });

    auto *title = new QWidget(this);
    title->setObjectName(QStringLiteral("OutlineTitle"));
    title->setAttribute(Qt::WA_StyledBackground);
    auto *titleLayout = new QHBoxLayout(title);
    titleLayout->setContentsMargins(10, 4, 4, 4);
    auto *label = new QLabel(tr("OUTLINE"), title);
    QFont font = label->font();
    font.setPointSizeF(font.pointSizeF() * 0.85);
    font.setWeight(QFont::DemiBold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.4);
    label->setFont(font);
    auto *close = new QToolButton(title);
    close->setIcon(QIcon(QStringLiteral(":/vn/icons/close-hover.svg")));
    close->setIconSize({14, 14});
    close->setFixedSize(18, 18);
    close->setToolTip(tr("Hide Outline (%1)").arg(m_outlineAction->shortcut().toString(QKeySequence::NativeText)));
    connect(close, &QToolButton::clicked, this, [this] { setOutlineShown(false); });
    titleLayout->addWidget(label);
    titleLayout->addStretch(1);
    titleLayout->addWidget(close);

    m_outlineDock = new QDockWidget(tr("Outline"), this);
    m_outlineDock->setObjectName(QStringLiteral("outline"));
    m_outlineDock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    m_outlineDock->setAllowedAreas(Qt::LeftDockWidgetArea);
    m_outlineDock->setTitleBarWidget(title);
    m_outlineDock->setWidget(m_outline);
    addDockWidget(Qt::LeftDockWidgetArea, m_outlineDock);
    resizeDocks({m_outlineDock}, {outlineWidth}, Qt::Horizontal);
}

void MainWindow::createStatusBar()
{
    statusBar()->setSizeGripEnabled(false);
    statusBar()->setContentsMargins(0, 0, 0, 0);
    // The view cells come first, as Word's view shortcuts: the Markdown
    // modes, Scroll | Columns, then the zoom. The mode buttons show the
    // mode actions, which follow the active group's tab.
    m_modeSwitch = new QWidget(this);
    m_modeSwitch->setObjectName(QStringLiteral("ModeSwitch"));
    auto *modeLayout = new QHBoxLayout(m_modeSwitch);
    modeLayout->setContentsMargins(6, 0, 6, 0);
    modeLayout->setSpacing(2);
    for (QAction *mode : m_modeGroup->actions()) {
        auto *button = new QToolButton(m_modeSwitch);
        button->setObjectName(QStringLiteral("IconButton"));
        button->setDefaultAction(mode);
        button->setIconSize({14, 14});
        button->setFixedSize(20, 20);
        button->setFocusPolicy(Qt::NoFocus);
        modeLayout->addWidget(button);
    }
    statusBar()->addPermanentWidget(m_modeSwitch);
    m_viewSwitch = new StatusGroup(this);
    m_viewSwitch->setObjectName(QStringLiteral("ViewSwitch"));
    auto *switchLayout = new QHBoxLayout(m_viewSwitch);
    switchLayout->setContentsMargins(6, 0, 6, 0);
    switchLayout->setSpacing(2);
    for (auto [button, icon, name, tip, columns] :
         {std::tuple{&m_scrollButton, "view-scroll", "ViewScroll", QT_TR_NOOP("Scroll"), false},
          std::tuple{&m_columnsButton, "view-columns", "ViewColumns", QT_TR_NOOP("Columns"), true}}) {
        *button = new QToolButton(m_viewSwitch);
        (*button)->setObjectName(QStringLiteral("IconButton"));
        (*button)->setProperty("viewSwitch", QLatin1String(name));
        (*button)->setIcon(QIcon(QStringLiteral(":/vn/icons/%1.svg").arg(QLatin1String(icon))));
        (*button)->setIconSize({14, 14});
        (*button)->setFixedSize(20, 20);
        (*button)->setCheckable(true);
        (*button)->setFocusPolicy(Qt::NoFocus);
        (*button)->setToolTip(tr(tip));
        switchLayout->addWidget(*button);
        connect(*button, &QToolButton::clicked, this, [this, columns] {
            if (DocumentTab *tab = currentTab())
                tab->setColumns(columns);
            updateStatus(); // (Clicking the shown view again leaves it checked.)
            if (columns) {
                if (DocumentTab *tab = currentTab(); tab && tab->showsColumns()) {
                    showAbove(new ReadPopup(tab, this), m_columnsButton, statusBar());
                }
            }
        });
    }
    statusBar()->addPermanentWidget(m_viewSwitch);
    for (QLabel **label :
         {&m_zoom, &m_range, &m_position, &m_indentation, &m_lineEnding, &m_encoding, &m_language}) {
        *label = new StatusCell(true, this);
        (*label)->setTextFormat(Qt::PlainText);
        statusBar()->addPermanentWidget(*label);
    }
    const auto clickable = [](QLabel *label, std::function<void()> handler) {
        static_cast<StatusCell *>(label)->setClickHandler(std::move(handler));
    };
    m_range->setObjectName(QStringLiteral("RangeStatus"));
    m_position->setObjectName(QStringLiteral("PositionStatus"));
    m_indentation->setObjectName(QStringLiteral("IndentationStatus"));
    clickable(m_indentation, [this] { showIndentationMenu(); });
    m_zoom->setObjectName(QStringLiteral("ZoomStatus"));
    m_lineEnding->setObjectName(QStringLiteral("LineEndingStatus"));
    m_encoding->setObjectName(QStringLiteral("EncodingStatus"));
    m_language->setObjectName(QStringLiteral("LanguageStatus"));
    clickable(m_zoom, [this] { showZoomPopup(); });
    clickable(m_lineEnding, [this] { showLineEndingMenu(); });
    clickable(m_encoding, [this] { showEncodingMenu(); });
    clickable(m_language, [this] { showLanguageMenu(); });
    m_moreStatus = new StatusCell(true, this);
    m_moreStatus->setObjectName(QStringLiteral("MoreStatus"));
    m_moreStatus->setText(QStringLiteral("…"));
    m_moreStatus->setToolTip(tr("More"));
    m_moreStatus->setAccessibleName(tr("More"));
    m_moreStatus->hide();
    clickable(m_moreStatus, [this] { showMoreStatusMenu(); });
    statusBar()->addPermanentWidget(m_moreStatus);
    statusBar()->addPermanentWidget(new DotGrip(this));
    statusBar()->installEventFilter(this); // (Its width: see fitStatusBar.)
}

DocumentTab *MainWindow::currentTab() const
{
    return m_activeGroup ? m_activeGroup->currentTab() : nullptr;
}

namespace {

void collectGroups(QWidget *node, QList<EditorGroup *> &out)
{
    if (auto *group = qobject_cast<EditorGroup *>(node)) {
        out.append(group);
    } else if (auto *splitter = qobject_cast<QSplitter *>(node)) {
        for (int i = 0; i < splitter->count(); ++i)
            collectGroups(splitter->widget(i), out);
    }
}

EvenSplitter *splitterOf(QWidget *node)
{
    return node ? qobject_cast<EvenSplitter *>(node->parentWidget()) : nullptr;
}

} // namespace

QList<EditorGroup *> MainWindow::groups() const
{
    QList<EditorGroup *> result;
    collectGroups(m_root, result);
    return result;
}

EditorGroup *MainWindow::mainGroup() const
{
    return groups().value(0);
}

EditorGroup *MainWindow::groupOf(DocumentTab *tab) const
{
    for (EditorGroup *group : groups()) {
        if (tab && group->indexOf(tab) >= 0)
            return group;
    }
    return nullptr;
}

EditorGroup *MainWindow::groupOfPage(const QWidget *page) const
{
    for (EditorGroup *group : groups()) {
        if (page && group->indexOfPage(page) >= 0)
            return group;
    }
    return nullptr;
}

QList<ItemTab *> MainWindow::itemTabs() const
{
    QList<ItemTab *> result;
    for (EditorGroup *group : groups()) {
        for (int i = 0; i < group->count(); ++i) {
            if (auto *item = qobject_cast<ItemTab *>(group->page(i)))
                result.append(item);
        }
    }
    return result;
}

void MainWindow::activateGroup(EditorGroup *group)
{
    if (!group || group == m_activeGroup || !groups().contains(group))
        return;
    m_activeGroup = group;
    m_groupHistory.removeAll(group);
    m_groupHistory.prepend(group);
    onCurrentTabChanged();
}

EditorGroup *MainWindow::createGroup()
{
    auto *group = new EditorGroup;
    wireGroup(group);
    createSplitButton(group);
    return group;
}

EvenSplitter *MainWindow::createSplitter(Qt::Orientation orientation)
{
    auto *splitter = new EvenSplitter(orientation);
    splitter->setHandleWidth(1);
    splitter->setChildrenCollapsible(false);
    return splitter;
}

EditorGroup *MainWindow::addGroup(EditorGroup *reference, SplitDirection direction)
{
    EvenSplitter *parent = splitterOf(reference);
    if (direction == SplitDirection::None || !parent || !groups().contains(reference))
        return reference;
    const Qt::Orientation orientation = direction == SplitDirection::Left || direction == SplitDirection::Right
                                            ? Qt::Horizontal
                                            : Qt::Vertical;
    const bool after = direction == SplitDirection::Right || direction == SplitDirection::Down;
    EditorGroup *group = createGroup();
    // gridview.ts addView(): a sibling in a branch of the same orientation,
    // else the reference becomes a branch of the two. The new group takes
    // half of the reference's space (workbench.editor.splitSizing "split").
    if (parent->count() == 1)
        parent->setOrientation(orientation);
    const int at = parent->indexOf(reference);
    QList<int> sizes = parent->sizes();
    if (parent->orientation() == orientation) {
        const int half = sizes.value(at) / 2;
        parent->insertWidget(at + (after ? 1 : 0), group);
        if (half > 0) {
            sizes[at] -= half;
            sizes.insert(at + (after ? 1 : 0), half);
            parent->setSizes(sizes);
        }
    } else {
        const int extent = orientation == Qt::Horizontal ? reference->width() : reference->height();
        EvenSplitter *branch = createSplitter(orientation);
        parent->replaceWidget(at, branch);
        branch->addWidget(after ? reference : group);
        branch->addWidget(after ? group : reference);
        if (extent > 1)
            branch->setSizes({extent / 2, extent - extent / 2});
        parent->setSizes(sizes);
        reference->show();
        branch->show();
    }
    group->show();
    SessionManager::instance().markDirty();
    return group;
}

void MainWindow::removeGroupIfEmpty(EditorGroup *group)
{
    const QList<EditorGroup *> all = groups();
    if (!group || group->count() > 0 || all.size() < 2 || !all.contains(group))
        return;
    EvenSplitter *parent = splitterOf(group);
    // editorPart.ts doRemoveEmptyGroup(): the most recently active of the
    // others takes over.
    // Focus left with the group's last tab, if it was in this window.
    QWidget *focus = QApplication::focusWidget();
    const bool hadFocus = !focus || isAncestorOf(focus);
    m_groupHistory.removeAll(group);
    if (m_activeGroup == group) {
        m_activeGroup = nullptr;
        EditorGroup *next = nullptr;
        for (EditorGroup *candidate : std::as_const(m_groupHistory)) {
            if (all.contains(candidate)) {
                next = candidate;
                break;
            }
        }
        group->hide();
        group->setParent(nullptr);
        collapse(parent);
        activateGroup(next ? next : groups().value(0));
    } else {
        group->hide();
        group->setParent(nullptr);
        collapse(parent);
    }
    group->disconnect(this);
    group->deleteLater();
    if (hadFocus && m_activeGroup) {
        if (DocumentTab *tab = m_activeGroup->currentTab())
            tab->editor()->setFocus();
        else
            m_activeGroup->setFocus();
    }
    SessionManager::instance().markDirty();
}

void MainWindow::collapse(EvenSplitter *splitter)
{
    if (!splitter || splitter->count() != 1)
        return;
    QWidget *only = splitter->widget(0);
    auto *branch = qobject_cast<EvenSplitter *>(only);
    // gridview.ts removeView(): a branch with one child is replaced by it,
    // and a child branch of its parent's orientation merges into the parent.
    if (splitter == m_root) {
        if (!branch)
            return;
        const QList<int> sizes = branch->sizes();
        m_root->setOrientation(branch->orientation());
        while (branch->count() > 0) {
            QWidget *child = branch->widget(0);
            m_root->addWidget(child);
            child->show();
        }
        branch->hide();
        branch->setParent(nullptr);
        branch->deleteLater();
        m_root->setSizes(sizes);
        return;
    }
    EvenSplitter *parent = splitterOf(splitter);
    const int at = parent->indexOf(splitter);
    QList<int> sizes = parent->sizes();
    if (branch && branch->orientation() == parent->orientation()) {
        const QList<int> inner = branch->sizes();
        int innerTotal = 0;
        for (int size : inner)
            innerTotal += size;
        const int outer = sizes.value(at);
        sizes.removeAt(at);
        int given = 0;
        for (int i = 0; i < inner.size(); ++i) {
            const int share = i == inner.size() - 1 ? outer - given
                                                    : (innerTotal > 0 ? outer * inner[i] / innerTotal : 0);
            given += share;
            sizes.insert(at + i, share);
        }
        for (int i = 0; branch->count() > 0; ++i) {
            QWidget *child = branch->widget(0);
            parent->insertWidget(at + i, child);
            child->show();
        }
        splitter->hide();
        splitter->setParent(nullptr);
        splitter->deleteLater();
        parent->setSizes(sizes);
        return;
    }
    parent->replaceWidget(at, only);
    only->show();
    parent->setSizes(sizes);
    splitter->deleteLater();
}

void MainWindow::splitEditor(SplitDirection direction)
{
    if (!m_activeGroup)
        return;
    // An item is open once: splitting moves it (as its tab menu's Split does).
    if (auto *item = qobject_cast<ItemTab *>(m_activeGroup->currentPage())) {
        receiveItem(item, addGroup(m_activeGroup, direction), -1);
        return;
    }
    splitTabs(m_activeGroup, m_activeGroup->selectedTabs(), direction);
}

EditorGroup *MainWindow::splitTabs(EditorGroup *group, const QList<DocumentTab *> &tabs, SplitDirection direction)
{
    DocumentTab *current = group->currentTab();
    EditorGroup *created = addGroup(group, direction);
    if (created == group)
        return group;
    for (DocumentTab *tab : tabs) {
        if (group->indexOf(tab) >= 0)
            copyTab(tab, created, -1);
    }
    // The copy of the current tab is the new group's current one.
    for (int i = 0; current && i < created->count(); ++i) {
        if (created->tab(i) && created->tab(i)->file() == current->file())
            created->setCurrentIndex(i);
    }
    activateGroup(created);
    if (DocumentTab *tab = created->currentTab())
        tab->editor()->setFocus();
    else
        created->setFocus();
    return created;
}

namespace {

QString orientationName(Qt::Orientation orientation)
{
    return orientation == Qt::Horizontal ? QStringLiteral("horizontal") : QStringLiteral("vertical");
}

} // namespace

QJsonObject MainWindow::saveNode(QWidget *node, const QHash<DocumentTab *, int> &ids,
                                 const QHash<const void *, int> &pending) const
{
    // Like VS Code's serialized grid (gridview.ts ISerializedNode): branches
    // with their orientation, children and sizes; leaves are groups.
    QJsonObject object;
    if (auto *group = qobject_cast<EditorGroup *>(node)) {
        QJsonArray tabs;
        for (int i = 0; i < group->count(); ++i) {
            const auto it = ids.constFind(group->tab(i));
            if (it != ids.constEnd())
                tabs.append(*it);
        }
        object[QStringLiteral("current")] = ids.value(group->currentTab(), -1);
        // Tabs still loading for this group, in their places.
        for (const auto &entry : m_pendingOpens) {
            const auto id = pending.constFind(entry.get());
            if (id == pending.constEnd() || entry->group != group)
                continue;
            qsizetype at = tabs.size();
            for (const QPointer<DocumentTab> &next : entry->before) {
                const auto nextId = next ? ids.constFind(next.data()) : ids.constEnd();
                if (nextId == ids.constEnd())
                    continue;
                for (qsizetype i = 0; i < at; ++i) {
                    if (tabs.at(i).toInt() == *nextId) {
                        at = i;
                        break;
                    }
                }
            }
            tabs.insert(at, *id);
            if (entry->current)
                object[QStringLiteral("current")] = *id;
        }
        object[QStringLiteral("tabs")] = tabs;
    } else if (auto *splitter = qobject_cast<QSplitter *>(node)) {
        QJsonArray children;
        QJsonArray sizes;
        const QList<int> current = splitter->sizes();
        for (int i = 0; i < splitter->count(); ++i) {
            children.append(saveNode(splitter->widget(i), ids, pending));
            sizes.append(current.value(i));
        }
        object[QStringLiteral("orientation")] = orientationName(splitter->orientation());
        object[QStringLiteral("sizes")] = sizes;
        object[QStringLiteral("children")] = children;
    }
    return object;
}

QJsonObject MainWindow::saveGrid(const QHash<DocumentTab *, int> &ids, const QHash<const void *, int> &pending) const
{
    QJsonObject grid;
    grid[QStringLiteral("root")] = saveNode(m_root, ids, pending);
    grid[QStringLiteral("active")] = int(groups().indexOf(m_activeGroup));
    return grid;
}

void MainWindow::restoreNode(const QJsonObject &node, EvenSplitter *parent, const QMap<int, DocumentTab *> &tabs,
                             QSet<DocumentTab *> &placed)
{
    if (node.contains(QStringLiteral("children"))) {
        const auto orientation = node.value(QStringLiteral("orientation")).toString() == QLatin1String("vertical")
                                     ? Qt::Vertical
                                     : Qt::Horizontal;
        EvenSplitter *splitter = createSplitter(orientation);
        parent->addWidget(splitter);
        const QJsonArray children = node.value(QStringLiteral("children")).toArray();
        for (const QJsonValue &child : children)
            restoreNode(child.toObject(), splitter, tabs, placed);
        QList<int> sizes;
        for (const QJsonValue &size : node.value(QStringLiteral("sizes")).toArray())
            sizes.append(qMax(1, size.toInt()));
        if (sizes.size() == splitter->count())
            splitter->setSizes(sizes);
        return;
    }
    EditorGroup *group = createGroup();
    parent->addWidget(group);
    for (const QJsonValue &id : node.value(QStringLiteral("tabs")).toArray())
        placeRestored(id.toInt(), group, tabs, placed);
    const int currentId = node.value(QStringLiteral("current")).toInt(-1);
    if (DocumentTab *current = tabs.value(currentId)) {
        group->setCurrentIndex(group->indexOf(current));
    } else {
        for (const auto &entry : std::as_const(m_pendingOpens)) {
            if (entry->restoreId == currentId && entry->group == group)
                entry->current = true;
        }
    }
}

void MainWindow::placeRestored(int id, EditorGroup *group, const QMap<int, DocumentTab *> &tabs,
                               QSet<DocumentTab *> &placed)
{
    if (DocumentTab *tab = tabs.value(id); tab && !placed.contains(tab)) {
        addTab(tab, group);
        placed.insert(tab);
        // Tabs still loading that came before it go before it.
        for (const auto &entry : std::as_const(m_pendingOpens)) {
            if (entry->restoreId >= 0 && entry->group == group)
                entry->before.append(tab);
        }
        return;
    }
    for (const auto &entry : std::as_const(m_pendingOpens)) {
        if (entry->restoreId == id && !entry->group) {
            entry->group = group;
            entry->order = m_restoreOrder++;
        }
    }
}

void MainWindow::restoreGrid(const QJsonObject &grid, const QMap<int, DocumentTab *> &tabs)
{
    QSet<DocumentTab *> placed;
    const QJsonObject root = grid.value(QStringLiteral("root")).toObject();
    // A root that is one group is a branch of one.
    const QJsonArray children = root.contains(QStringLiteral("tabs")) ? QJsonArray{root}
                                                                       : root.value(QStringLiteral("children")).toArray();
    EditorGroup *initial = mainGroup();
    if (!children.isEmpty() && initial && initial->count() == 0) {
        // The saved grid replaces the empty group a window starts with.
        m_root->setOrientation(root.value(QStringLiteral("orientation")).toString() == QLatin1String("vertical")
                                   ? Qt::Vertical
                                   : Qt::Horizontal);
        for (const QJsonValue &child : children)
            restoreNode(child.toObject(), m_root, tabs, placed);
        m_groupHistory.removeAll(initial);
        if (m_activeGroup == initial)
            m_activeGroup = nullptr;
        initial->setParent(nullptr);
        initial->disconnect(this);
        initial->deleteLater();
        QList<int> sizes;
        for (const QJsonValue &size : root.value(QStringLiteral("sizes")).toArray())
            sizes.append(qMax(1, size.toInt()));
        if (sizes.size() == m_root->count())
            m_root->setSizes(sizes);
    }
    const QList<EditorGroup *> all = groups();
    EditorGroup *active = all.value(grid.value(QStringLiteral("active")).toInt(-1));
    if (!active)
        active = m_activeGroup ? m_activeGroup : all.value(0);
    QList<int> ids = tabs.keys();
    for (const auto &entry : std::as_const(m_pendingOpens)) {
        if (entry->restoreId >= 0)
            ids.append(entry->restoreId);
    }
    std::sort(ids.begin(), ids.end());
    for (int id : std::as_const(ids))
        placeRestored(id, active, tabs, placed);
    // Forced: the active group may have been removed above.
    m_activeGroup = nullptr;
    activateGroup(active);
    // A group that held only item tabs (not restored) is left out, unless
    // a tab still loading goes there.
    for (EditorGroup *group : groups()) {
        const bool awaited = std::any_of(m_pendingOpens.cbegin(), m_pendingOpens.cend(),
                                         [group](const auto &entry) { return entry->group == group; });
        if (!awaited)
            removeGroupIfEmpty(group);
    }
}

void MainWindow::focusNextGroup(int step)
{
    const QList<EditorGroup *> all = groups();
    const int at = int(all.indexOf(m_activeGroup));
    if (all.size() < 2 || at < 0)
        return;
    EditorGroup *next = all[(at + step + all.size()) % all.size()];
    activateGroup(next);
    if (DocumentTab *tab = next->currentTab())
        tab->editor()->setFocus();
    else
        next->setFocus();
}

void MainWindow::newFile()
{
    addTab(new DocumentTab);
}

bool MainWindow::openFile(const QString &path, std::function<void(DocumentTab *)> opened)
{
    // A file opened here (from the file manager, say) is to be seen: not
    // behind a floating figure, with the keys.
    if (FigureLightbox *box = lightbox())
        box->dismiss();
    // Open files are registered under their canonical path: one lookup
    // instead of resolving every open tab's path.
    std::shared_ptr<TextFile> file = TextFile::find(path);
    if (file && !QFileInfo(path).canonicalFilePath().isEmpty()) {
        for (EditorGroup *group : groups()) {
            for (int i = 0; i < group->count(); ++i) {
                if (group->tab(i) && group->tab(i)->file() == file.get()) {
                    activateGroup(group);
                    group->setCurrentIndex(i);
                    if (opened)
                        opened(group->tab(i));
                    return true;
                }
            }
        }
    }

    // Open in another window: a new tab on the same document.
    if (!file) {
        const auto loading = TextFile::findLoading(path);
        if (loading && std::any_of(m_pendingOpens.cbegin(), m_pendingOpens.cend(),
                                   [&loading](const auto &entry) { return entry->file == loading; }))
            return true;
        // A very big file takes long and much memory: only when asked for.
        const qint64 size = loading ? 0 : QFileInfo(path).size();
        if (size >= TextFile::confirmLoadBytes && !confirmLargeOpen(path, size))
            return false;
        file = loading ? loading : TextFile::create();
        // (A pack is unpacked first, whatever its size.)
        if (loading || size >= TextFile::largeLoadBytes || (Pack::isPackPath(path) && QFileInfo(path).isFile())) {
            auto pending = std::make_shared<PendingOpen>();
            pending->file = file;
            pending->path = path;
            pending->opened = std::move(opened);
            watchLoad(pending);
            if (!loading)
                file->loadAsync(path);
            return true;
        }
        if (!file->load(path)) {
            Settings::instance().removeRecentFile(path);
            plainWarning(this, tr("Open File"),
                         tr("Could not open %1:\n%2").arg(QDir::toNativeSeparators(path), file->errorString()));
            return false;
        }
    }
    auto *tab = new DocumentTab(file);
    addTab(tab);
    Settings::instance().addRecentFile(QFileInfo(path).absoluteFilePath());
    if (opened)
        opened(tab);
    return true;
}

void MainWindow::watchLoad(const std::shared_ptr<PendingOpen> &pending)
{
    m_pendingOpens.append(pending);
    // Cancelled with the window (~MainWindow); the entry holds the file.
    connect(pending->file.get(), &TextFile::loadFinished, this,
            [this, weak = std::weak_ptr<PendingOpen>(pending)](bool ok) {
                if (const auto entry = weak.lock()) {
                    entry->finished = true;
                    entry->ok = ok;
                }
                finishPendingOpens();
            });
    statusBar()->showMessage(tr("Opening %1...").arg(QDir::toNativeSeparators(pending->path)));
}

void MainWindow::restoreLater(int id, const std::shared_ptr<TextFile> &file, const QString &path,
                              const QJsonObject &entry, std::function<void(DocumentTab *)> prepare)
{
    auto pending = std::make_shared<PendingOpen>();
    pending->file = file;
    pending->path = path;
    pending->opened = std::move(prepare);
    pending->restoreId = id;
    pending->sessionEntry = entry;
    watchLoad(pending);
}

QList<MainWindow::PendingSessionTab> MainWindow::pendingSessionTabs() const
{
    QList<PendingSessionTab> tabs;
    for (const auto &entry : m_pendingOpens) {
        if (entry->restoreId >= 0)
            tabs.append({entry.get(), entry->sessionEntry});
    }
    return tabs;
}

void MainWindow::addRestoredTab(const PendingOpen &entry)
{
    // The file is registered now, unless a file of that path was meanwhile.
    std::shared_ptr<TextFile> file = TextFile::find(entry.path);
    auto *tab = new DocumentTab(file ? file : entry.file);
    if (entry.opened)
        entry.opened(tab);
    EditorGroup *group = entry.group && groups().contains(entry.group) ? entry.group.data() : m_activeGroup;
    int index = -1;
    for (const QPointer<DocumentTab> &next : entry.before) {
        if (next && groupOf(next) == group) {
            const int at = group->indexOf(next);
            index = index < 0 ? at : qMin(index, at);
        }
    }
    // addTab() shows and focuses the tab; one restored late only shows if it
    // was its group's current one, and takes nothing else from the user.
    EditorGroup *active = m_activeGroup;
    DocumentTab *shown = group->currentTab();
    const QPointer<QWidget> focus = QApplication::focusWidget();
    addTab(tab, group, index);
    // Those still loading that come before it go before it.
    for (const auto &other : std::as_const(m_pendingOpens)) {
        if (other->restoreId >= 0 && other->group == group && other->order < entry.order)
            other->before.append(tab);
    }
    if (!entry.current && shown)
        group->setCurrentIndex(group->indexOf(shown));
    // Focus first: it makes its group the active one.
    if (focus && focus->isVisible())
        focus->setFocus();
    if (active && groups().contains(active))
        activateGroup(active);
}

// Tabs for the files that have loaded: a restored one, which has its place,
// as soon as it has (one per turn of the event loop, so that a session of big
// files does not set up all their tabs at once); an opened one not past one
// still loading that was asked for earlier.
void MainWindow::finishPendingOpens()
{
    const auto restored = std::find_if(m_pendingOpens.begin(), m_pendingOpens.end(), [](const auto &entry) {
        return entry->restoreId >= 0 && entry->finished;
    });
    if (restored != m_pendingOpens.end()) {
        const std::shared_ptr<PendingOpen> entry = *restored;
        m_pendingOpens.erase(restored);
        if (m_pendingOpens.isEmpty())
            statusBar()->clearMessage();
        // A file that cannot be read is left out, as at restore.
        if (entry->ok)
            addRestoredTab(*entry);
        QTimer::singleShot(0, this, &MainWindow::finishPendingOpens);
    }
    for (;;) {
        const auto next = std::find_if(m_pendingOpens.begin(), m_pendingOpens.end(),
                                       [](const auto &entry) { return entry->restoreId < 0; });
        if (next == m_pendingOpens.end() || !(*next)->finished)
            break;
        const std::shared_ptr<PendingOpen> entry = *next;
        m_pendingOpens.erase(next);
        if (m_pendingOpens.isEmpty())
            statusBar()->clearMessage();
        if (!entry->ok) {
            Settings::instance().removeRecentFile(entry->path);
            plainWarning(this, tr("Open File"),
                         tr("Could not open %1:\n%2")
                             .arg(QDir::toNativeSeparators(entry->path), entry->file->errorString()));
            continue;
        }
        // Another window may have opened the same file meanwhile.
        if (TextFile::find(entry->path) != entry->file) {
            openFile(entry->path, std::move(entry->opened));
            continue;
        }
        auto *tab = new DocumentTab(entry->file);
        addTab(tab);
        Settings::instance().addRecentFile(QFileInfo(entry->path).absoluteFilePath());
        showPackNotice(entry->file.get());
        if (entry->opened)
            entry->opened(tab);
    }
    if (m_closeWhenOpened && !isOpening())
        closeIfNoTabs(*std::exchange(m_closeWhenOpened, std::nullopt));
}

void MainWindow::adoptTab(DocumentTab *tab)
{
    addTab(tab);
}

static void showAutoSaveFailure(QStatusBar *bar, DocumentTab *tab)
{
    // Never overwrite a file changed on disk without asking.
    if (tab->file()->hasSaveConflict()) {
        const QString reason = tab->file()->errorString();
        // What to do first, and the file by its name: the status bar cuts
        // a long message short, and the reason can hold two paths.
        const QString name = QFileInfo(tab->path()).fileName();
        bar->showMessage(reason.isEmpty()
                             ? MainWindow::tr("Auto save skipped: %1 changed on disk. Save it to choose what to do.").arg(name)
                             : MainWindow::tr("Auto save skipped for %1. Save it to choose what to do. %2").arg(name, reason),
                         8000);
        return;
    }
    bar->showMessage(
        MainWindow::tr("Auto save failed for %1: %2").arg(QDir::toNativeSeparators(tab->path()), tab->errorString()), 5000);
}

void MainWindow::addTab(DocumentTab *tab, EditorGroup *group, int index)
{
    if (!group || !groups().contains(group))
        group = m_activeGroup;
    activateGroup(group);

    connect(tab, &DocumentTab::modificationChanged, this, [this, tab] { updateTabTitle(tab); });
    connect(tab, &DocumentTab::titleChanged, this, [this, tab] { updateTabTitle(tab); });
    // This connection follows the tab when it moves between windows. A
    // conflict always belongs to the tab that saved, even in the background.
    connect(tab, &DocumentTab::saveFailed, this, [this, tab](bool automatic) {
        if (automatic)
            showAutoSaveFailure(statusBar(), tab);
        else if (tab->file()->hasSaveConflict())
            resolveSaveConflict(tab);
        else
            plainWarning(this, tr("Save"), tr("Could not save %1:\n%2")
                                               .arg(QDir::toNativeSeparators(tab->path()), tab->errorString()));
    });
    connect(tab, &DocumentTab::layoutsNotSaved, this, [this, tab](const QString &reason) {
        statusBar()->showMessage(tr("The reading layouts of %1 are kept only until it is closed: they could not be saved. %2")
                                     .arg(tab->displayName(), reason),
                                 8000);
    });
    connect(tab, &DocumentTab::cursorPositionChanged, this, [this, tab] {
        if (tab == currentTab())
            updateStatus();
    });
    connect(tab, &DocumentTab::viewModeChanged, this, [this, tab] {
        updateModeControls();
        if (tab == currentTab()) // (View Only has cells of its own, in columns too.)
            updateStatus();
    });
    // A change made elsewhere (the file on disk, another view of it) takes
    // the caret along without a word from the view.
    connect(tab, &DocumentTab::textChanged, this, [this, tab] {
        if (tab == currentTab())
            m_statusTimer->start();
    });
    connect(tab, &DocumentTab::indentationChanged, this, [this, tab] {
        if (tab == currentTab())
            updateStatus();
    });
    connect(tab, &DocumentTab::formatChanged, this, [this, tab] {
        if (tab != currentTab())
            return;
        updateStatus();
        updateModeControls();
        updateOutlineVisibility();
        if (tab->isMarkdown())
            m_outlineTimer->start();
    });
    // Anything that changes what a session would store.
    auto &session = SessionManager::instance();
    // A save may advance the disk baseline while newer edits keep the
    // document modified, without a modificationChanged signal.
    connect(tab->file(), &TextFile::savingChanged, &session, &SessionManager::markDirty, Qt::UniqueConnection);
    connect(tab, &DocumentTab::textChanged, &session, &SessionManager::markDirty);
    connect(tab, &DocumentTab::modificationChanged, &session, &SessionManager::markDirty);
    connect(tab, &DocumentTab::formatChanged, &session, &SessionManager::markDirty);
    connect(tab, &DocumentTab::viewModeChanged, &session, &SessionManager::markDirty);
    connect(tab, &DocumentTab::indentationChanged, &session, &SessionManager::markDirty);
    // Scroll or columns, their count and width, ... (saveReadLayout).
    connect(tab, &DocumentTab::readStateChanged, &session, &SessionManager::markDirty);
    session.markDirty();

    // One timer per tab, restarted on each edit; it travels with the tab.
    QTimer *saveTimer = autoSaveTimer(tab);
    if (!saveTimer) {
        saveTimer = new QTimer(tab);
        saveTimer->setObjectName(QStringLiteral("autoSave"));
        saveTimer->setSingleShot(true);
        saveTimer->setInterval(1000);
    }
    connect(saveTimer, &QTimer::timeout, this, [this, tab] { autoSave(tab); });
    connect(tab, &DocumentTab::textChanged, this, [this, tab, saveTimer] {
        if (m_autoSaveMode == QLatin1String("afterDelay") && tab->isModified()
            && !tab->path().isEmpty())
            saveTimer->start();
    });
    // (The document has it only when it is saved.)
    connect(tab, &DocumentTab::cellTyped, this, [this, tab, saveTimer] {
        if (m_autoSaveMode == QLatin1String("afterDelay") && !tab->path().isEmpty())
            saveTimer->start();
    });
    connect(tab, &DocumentTab::linkActivated, this, [this, tab](const QString &url) { openLink(tab, url); });
    connect(tab, &DocumentTab::notice, this, [this](const QString &text) { statusBar()->showMessage(text, 8000); });
    // Pictures, tables and the like asked for on their own open over this
    // window, beside it or in a window (itemPlace()).
    tab->setItemHandler([this, guard = QPointer<DocumentTab>(tab)](const ItemRequest &request) {
        return guard && openItem(guard, request) != nullptr;
    });
    connect(tab, &DocumentTab::filesDropped, this, [this](const QStringList &files) {
        for (const QString &file : files)
            openFile(file);
    });
    connect(tab, &DocumentTab::textChanged, this, [this, tab] {
        if (tab == currentTab() && !m_outlineDock->isHidden() && tab->isMarkdown())
            m_outlineTimer->start();
    });

    const int at = group->addTab(tab, tab->displayName(), index);
    updateTabTitle(tab);
    group->setCurrentIndex(at);
    connect(tab, &DocumentTab::zoomChanged, this, [this, tab] {
        if (tab == currentTab())
            updateStatus();
    });
    connect(tab, &DocumentTab::readStateChanged, this, [this, tab] {
        if (tab == currentTab())
            updateStatus();
    });
    tab->editor()->setFocus();
}

void MainWindow::openWithDialog()
{
    const QStringList paths = QFileDialog::getOpenFileNames(this, tr("Open File"));
    for (const QString &path : paths)
        openFile(path);
}

namespace {

std::function<MainWindow::SaveConflictChoice(DocumentTab *)> &saveConflictHandler()
{
    static std::function<MainWindow::SaveConflictChoice(DocumentTab *)> handler;
    return handler;
}

} // namespace

void MainWindow::setSaveConflictHandler(std::function<SaveConflictChoice(DocumentTab *)> handler)
{
    saveConflictHandler() = std::move(handler);
}

namespace {

std::function<bool(const QString &)> &launchConfirmer()
{
    static std::function<bool(const QString &)> confirmer;
    return confirmer;
}

std::function<bool(const QString &)> &largeOpenConfirmer()
{
    static std::function<bool(const QString &)> confirmer;
    return confirmer;
}

std::function<void(const QUrl &)> &urlOpener()
{
    static std::function<void(const QUrl &)> opener;
    return opener;
}

} // namespace

void MainWindow::setLaunchConfirmer(std::function<bool(const QString &)> confirmer)
{
    launchConfirmer() = std::move(confirmer);
}

void MainWindow::setLargeOpenConfirmer(std::function<bool(const QString &)> confirmer)
{
    largeOpenConfirmer() = std::move(confirmer);
}

void MainWindow::setUrlOpener(std::function<void(const QUrl &)> opener)
{
    urlOpener() = std::move(opener);
}

void MainWindow::openUrl(const QUrl &url)
{
    if (const auto &opener = urlOpener())
        opener(url);
    else
        QDesktopServices::openUrl(url);
}

bool MainWindow::confirmLargeOpen(const QString &path, qint64 size)
{
    if (const auto &confirmer = largeOpenConfirmer())
        return confirmer(path);
    QMessageBox box(QMessageBox::Warning, productName(),
                    tr("%1 is %2. Opening it may take a while and use a lot of memory.")
                        .arg(QFileInfo(path).fileName(), QLocale().formattedDataSize(size)),
                    QMessageBox::NoButton, this);
    makePlainText(box); // Names the file.
    QPushButton *open = box.addButton(tr("Open"), QMessageBox::AcceptRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    return box.clickedButton() == open;
}

bool MainWindow::confirmLaunch(const QString &target, const QString &fileName, LaunchKind kind)
{
    if (const auto &confirmer = launchConfirmer())
        return confirmer(target);
    // Plain text (the target comes from the document), all in the main label:
    // the informative one guesses the format. Direction overrides and other
    // invisible characters are spelled out: "\u{202E}exe.txt" is not
    // "txt.exe" in disguise.
    QString shown = md::withVisibleControls(target);
    if (!fileName.isEmpty())
        shown += u"\n\n" + tr("File name: %1").arg(md::withVisibleControls(fileName));
    const QString what = kind == LaunchKind::Program ? tr("This link would run a program:")
                                                     : tr("This link opens a file in another app:");
    QMessageBox box(QMessageBox::Warning, productName(),
                    tr("%1\n\n%2\n\nOnly continue if you trust this document and the file.").arg(what, shown),
                    QMessageBox::NoButton, this);
    box.setTextFormat(Qt::PlainText);
    QPushButton *open = box.addButton(tr("Open Anyway"), QMessageBox::AcceptRole);
    QPushButton *cancel = box.addButton(tr("Don't Open"), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    box.exec();
    return box.clickedButton() == open;
}

MainWindow::SaveConflictChoice MainWindow::askSaveConflict(DocumentTab *tab)
{
    if (const auto &handler = saveConflictHandler())
        return handler(tab);
    // VS Code's save conflict notification, without Compare (not yet).
    const QString reason = tab->file()->errorString();
    QMessageBox box(QMessageBox::Warning, productName(),
                    reason.isEmpty()
                        ? tr("%1 has been changed on disk since you opened or last saved it.").arg(tab->displayName())
                        : tr("%1\n\n%2").arg(tab->displayName(), reason),
                    QMessageBox::NoButton, this);
    box.setInformativeText(tr("Overwrite it with your version, or revert to the version on disk and lose your changes?"));
    makePlainText(box); // Names the file.
    QPushButton *overwrite = box.addButton(tr("&Overwrite"), QMessageBox::AcceptRole);
    QPushButton *revert = box.addButton(tr("&Revert"), QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() == overwrite)
        return SaveConflictChoice::Overwrite;
    if (box.clickedButton() == revert)
        return SaveConflictChoice::Revert;
    return SaveConflictChoice::Cancel;
}

bool MainWindow::resolveSaveConflict(DocumentTab *tab)
{
    TextFile *file = tab->file();
    bool ok = false;
    switch (askSaveConflict(tab)) {
    case SaveConflictChoice::Overwrite:
        ok = file->save(file->path(), true);
        break;
    case SaveConflictChoice::Revert:
        // Nothing is left unsaved afterwards, which is what callers ask.
        ok = file->revert();
        break;
    case SaveConflictChoice::Cancel:
        return false;
    }
    if (!ok)
        plainWarning(this, tr("Save"), tr("Could not save %1:\n%2")
                                           .arg(QDir::toNativeSeparators(file->path()), file->errorString()));
    return ok;
}

bool MainWindow::save(DocumentTab *tab)
{
    if (tab->path().isEmpty())
        return saveAs(tab);
    if (!tab->save(tab->path())) {
        if (tab->file()->hasSaveConflict())
            return resolveSaveConflict(tab);
        plainWarning(this, tr("Save"), tr("Could not save %1:\n%2")
                                           .arg(QDir::toNativeSeparators(tab->path()), tab->errorString()));
        return false;
    }
    updateTabTitle(tab);
    return true;
}

bool MainWindow::saveAs(DocumentTab *tab)
{
    tab->file()->waitForSave();
    const QString suggested = tab->path().isEmpty() ? tr("Untitled.md") : tab->path();
    const QString path = QFileDialog::getSaveFileName(this, tr("Save As"), suggested);
    if (path.isEmpty())
        return false;
    // A pack saved as a document of its own: its pictures go beside it.
    const std::shared_ptr<Pack> pack = Pack::isPackPath(path) ? nullptr : tab->file()->pack();
    const QStringList replaced = tab->file()->replacedBySave(path);
    if (!replaced.isEmpty()) {
        const qsizetype most = 10;
        QString names = replaced.first(qMin(most, replaced.size())).join(u'\n');
        if (replaced.size() > most)
            names += u'\n' + tr("and %1 more").arg(replaced.size() - most);
        QMessageBox box(QMessageBox::Warning, tr("Save As"),
                        tr("Other files with the names of its pictures are there already. Replace them?"),
                        QMessageBox::NoButton, this);
        box.setInformativeText(
            tr("In %1:").arg(QDir::toNativeSeparators(QFileInfo(path).absoluteDir().filePath(QStringLiteral("assets"))))
            + u'\n' + names);
        makePlainText(box);
        QPushButton *replace = box.addButton(tr("&Replace"), QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(QMessageBox::Cancel));
        box.exec();
        if (box.clickedButton() != replace)
            return false;
    }
    // (Asked just now, or by the file dialog. A file that changed on disk is
    // still asked about: that is only of the document's own path.)
    if (!(replaced.isEmpty() ? tab->save(path) : tab->file()->save(path, true))) {
        plainWarning(this, tr("Save As"),
                     tr("Could not save %1:\n%2").arg(QDir::toNativeSeparators(path), tab->errorString()));
        return false;
    }
    updateTabTitle(tab);
    onCurrentTabChanged();
    if (pack && pack->keptEntries() > 0)
        statusBar()->showMessage(tr("The pack also had files of other apps. They are only in the pack."), 10000);
    return true;
}

void MainWindow::showPackNotice(TextFile *file)
{
    if (file->pack() && file->pack()->unsafePictures() > 0)
        statusBar()->showMessage(tr("Some files in the pack have names that are not safe here. They are not shown."), 10000);
}

void MainWindow::packDocument(DocumentTab *tab)
{
    TextFile *file = tab->file();
    if (!tab->isMarkdown())
        return;
    file->takeCellText();
    // As it is on the screen now: what is typed while the pack is made is not in it.
    pack::Job job;
    {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const auto restore = qScopeGuard([] { QApplication::restoreOverrideCursor(); });
        job.plan = pack::plan(tab->text(), file->contentFolder(), MarkdownModel::options(), file->pack().get());
    }
    job.source = file->pack();
    job.crlf = file->lineEnding() == TextFile::LineEnding::CRLF;
    job.layouts = file->readingLayouts()->exported();
    job.documentPath = file->path();
    job.layoutFolder = file->layoutFolder();

    if (const QString asked = pack::question(job.plan); !asked.isEmpty()) {
        QMessageBox box(QMessageBox::Question, tr("Pack into One File"),
                        (job.source ? tr("Pack a clean copy of %1?") : tr("Pack %1 into one file?")).arg(tab->displayName()),
                        QMessageBox::NoButton, this);
        box.setInformativeText(wrappable(asked));
        makePlainText(box); // Names files.
        QPushButton *go = box.addButton(tr("&Pack…"), QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(go);
        const QPointer<DocumentTab> guard(tab);
        box.exec();
        if (box.clickedButton() != go || !guard)
            return;
    }

    QString name = job.documentPath.isEmpty() ? tr("Untitled") : QFileInfo(job.documentPath).completeBaseName();
    const QDir folder = job.documentPath.isEmpty() ? QDir::home() : QFileInfo(job.documentPath).absoluteDir();
    const QString suffix = QStringLiteral(".textpack");
    if (job.source) {
        // Not the open pack's own name: that one stays as it is.
        const QString own = name;
        name = tr("%1 copy").arg(own);
        for (int i = 2; QFileInfo::exists(folder.filePath(name + suffix)); ++i)
            name = tr("%1 copy %2").arg(own).arg(i);
    }
    job.target = QFileDialog::getSaveFileName(this, tr("Pack into One File"), folder.filePath(name + suffix),
                                              tr("Packed documents (*.textpack)"));
    if (job.target.isEmpty())
        return;
    if (!Pack::isPackPath(job.target)) {
        job.target += suffix;
        // (The dialog asked about the name without the ending.)
        if (QFileInfo::exists(job.target)) {
            QMessageBox box(QMessageBox::Warning, tr("Pack into One File"),
                            tr("%1 already exists.\nDo you want to replace it?").arg(QFileInfo(job.target).fileName()),
                            QMessageBox::Yes | QMessageBox::No, this);
            makePlainText(box);
            box.setDefaultButton(QMessageBox::No);
            if (box.exec() != QMessageBox::Yes)
                return;
        }
    }
    const QString shown = QDir::toNativeSeparators(job.target);
    if (TextFile::find(job.target) || TextFile::findLoading(job.target)) {
        plainWarning(this, tr("Pack into One File"),
                     tr("%1 is open. Close it first, or choose another name.").arg(shown));
        return;
    }
    statusBar()->showMessage(tr("Packing %1...").arg(shown));
    // The job has all it needs: the tab, and the window, may close meanwhile.
    QThreadPool::globalInstance()->start([window = QPointer<MainWindow>(this), job, shown] {
        QString error;
        const bool ok = pack::run(job, &error);
        QMetaObject::invokeMethod(qApp, [window, ok, error, shown, left = pack::report(job.plan)] {
            if (!window)
                return;
            window->statusBar()->clearMessage();
            if (!ok) {
                plainWarning(window, tr("Pack into One File"), tr("Could not save %1:\n%2").arg(shown, error));
                return;
            }
            if (left.isEmpty()) {
                window->statusBar()->showMessage(tr("Packed into %1").arg(shown), 10000);
                return;
            }
            auto *box = new QMessageBox(QMessageBox::Information, tr("Pack into One File"),
                                        tr("Packed into %1").arg(QFileInfo(shown).fileName()), QMessageBox::Ok, window);
            box->setInformativeText(wrappable(left));
            makePlainText(*box);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        });
    });
}

bool MainWindow::confirmDiscard(DocumentTab *tab)
{
    tab->file()->waitForSave();
    tab->file()->takeCellText();
    if (!tab->isModified())
        return true;
    if (EditorGroup *group = groupOf(tab)) {
        activateGroup(group);
        group->setCurrentIndex(group->indexOf(tab));
    }
    // Laid out like Windows Notepad's prompt: no icon, Save / Don't Save / Cancel.
    QMessageBox box(QMessageBox::NoIcon, productName(),
                    tr("Do you want to save changes to %1?").arg(tab->displayName()),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
    // Alt+S and Alt+N, as in VS Code (abstractTaskService.ts "&&Save",
    // "Do&&n't Save"); Esc cancels.
    box.button(QMessageBox::Save)->setText(tr("&Save"));
    box.button(QMessageBox::Discard)->setText(tr("Do&n't Save"));
    makePlainText(box); // Names the file.
    if (auto *label = box.findChild<QLabel *>(QStringLiteral("qt_msgbox_label"))) {
        // A larger question on the left with room around it, buttons below.
        QFont font = label->font();
        font.setPointSizeF(font.pointSizeF() * 1.3);
        label->setFont(font);
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        label->setMinimumWidth(360);
        label->setContentsMargins(4, 8, 4, 16);
    }
    box.setDefaultButton(QMessageBox::Save);
    const auto answer = box.exec();
    if (answer == QMessageBox::Save)
        return save(tab);
    return answer == QMessageBox::Discard;
}

bool MainWindow::closeTab(EditorGroup *group, int index, bool closingAfterDrag)
{
    if (auto *item = qobject_cast<ItemTab *>(group->page(index))) {
        const bool hadFocus = item->isAncestorOf(QApplication::focusWidget());
        detachItem(item);
        item->deleteLater();
        if (hadFocus && groups().contains(group) && group == m_activeGroup && group->currentTab())
            group->currentTab()->editor()->setFocus();
        closeIfNoTabs(closingAfterDrag);
        return true;
    }
    DocumentTab *tab = group->tab(index);
    if (!tab)
        return false;
    // A save still running that then fails has just said so and asked what
    // to do: the tab stays, rather than a second question on top of that.
    if (tab->file()->isSaving() && !tab->file()->waitForSave())
        return false;
    // Only the last tab of a document asks; the others just go (and leave
    // what was typed in them to the rest).
    tab->file()->takeCellText();
    if (tab->otherViews().isEmpty() && !confirmDiscard(tab))
        return false;
    tab->setClosing();
    // Its pictures and tables shown on their own go with it.
    closeItemsOf(tab);
    const bool hadFocus = tab->isAncestorOf(QApplication::focusWidget());
    {
        const QScopedValueRollback<bool> removing(m_removingTab, true);
        group->removeTab(group->indexOf(tab));
    }
    tab->deleteLater();
    // Like VS Code, focus stays in the group, on its next tab.
    if (hadFocus && group == m_activeGroup && group->currentTab())
        group->currentTab()->editor()->setFocus();
    removeGroupIfEmpty(group);
    // Its changes were saved or discarded; drop the backup now.
    if (!closeIfNoTabs(closingAfterDrag))
        SessionManager::instance().sync();
    return true;
}

bool MainWindow::closeIfNoTabs(bool closingAfterDrag)
{
    // Item tabs (of documents in other windows) count as tabs here.
    const QList<EditorGroup *> all = groups();
    const bool hasTabs = std::any_of(all.cbegin(), all.cend(), [](EditorGroup *group) { return group->count() > 0; });
    // Dragging the last tab out keeps its existing close behavior.
    if (hasTabs
        || (!closingAfterDrag && Settings::instance().text(key::lastTabClosed) != QLatin1String("close")))
        return false;
    // Files loading in the background still need their window: decide again
    // once they are in (finishPendingOpens), if none of them made a tab.
    if (isOpening()) {
        m_closeWhenOpened = closingAfterDrag;
        return false;
    }
    return close();
}

int MainWindow::tabCount() const
{
    return int(tabs().size());
}

QList<DocumentTab *> MainWindow::tabs() const
{
    QList<DocumentTab *> result;
    for (EditorGroup *group : groups()) {
        for (int i = 0; i < group->count(); ++i) {
            if (DocumentTab *tab = group->tab(i))
                result.append(tab);
        }
    }
    return result;
}

int MainWindow::currentTabIndex() const
{
    DocumentTab *tab = currentTab();
    return tab ? int(tabs().indexOf(tab)) : -1;
}

void MainWindow::setCurrentTabIndex(int index)
{
    DocumentTab *tab = tabs().value(index);
    if (EditorGroup *group = groupOf(tab)) {
        activateGroup(group);
        group->setCurrentIndex(group->indexOf(tab));
    }
}

bool MainWindow::closeTabs(int index, CloseScope scope)
{
    return closeTabs(m_activeGroup, index, scope);
}

bool MainWindow::closeTabs(EditorGroup *group, int index, CloseScope scope)
{
    if (!group->page(index))
        return false;
    // Guarded: closing a document closes its item tabs, which may be among them.
    QList<QPointer<QWidget>> victims;
    for (int i = 0; i < group->count(); ++i) {
        const DocumentTab *tab = group->tab(i);
        if (scope == CloseScope::Saved && tab) {
            tab->file()->waitForSave();
            tab->file()->takeCellText();
        }
        const bool hit = scope == CloseScope::All || (scope == CloseScope::This && i == index)
                         || (scope == CloseScope::Others && i != index) || (scope == CloseScope::Right && i > index)
                         || (scope == CloseScope::Saved && !(tab && tab->isModified()));
        if (hit)
            victims.append(group->page(i));
    }
    // One session write for all of them, not one per tab.
    const SessionManager::SyncBatch batch;
    for (const QPointer<QWidget> &page : std::as_const(victims)) {
        if (!page || group->indexOfPage(page) < 0)
            continue;
        if (!closeTab(group, group->indexOfPage(page)))
            return false;
    }
    return true;
}

void MainWindow::showTabContextMenu(EditorGroup *group, int index, const QPoint &globalPos)
{
    if (auto *item = qobject_cast<ItemTab *>(group->page(index))) {
        showItemContextMenu(group, item, globalPos);
        return;
    }
    DocumentTab *tab = group->tab(index);
    if (!tab)
        return;
    const bool hasPath = !tab->path().isEmpty();
    QMenu menu(this);
    const auto close = [this, group, tab](CloseScope scope) {
        return [this, group, tab, scope] { closeTabs(group, group->indexOf(tab), scope); };
    };
    menu.addAction(tr("Close"), this, close(CloseScope::This));
    menu.addAction(tr("Close Others"), this, close(CloseScope::Others))->setEnabled(group->count() > 1);
    menu.addAction(tr("Close to the Right"), this, close(CloseScope::Right))
        ->setEnabled(index < group->count() - 1);
    menu.addAction(tr("Close Saved"), this, close(CloseScope::Saved));
    menu.addAction(tr("Close All"), this, close(CloseScope::All));
    menu.addSeparator();
    menu.addAction(tr("Copy Path"), this, [tab] {
        QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(tab->path()));
    })->setEnabled(hasPath);
    menu.addAction(tr("Reveal in File Manager"), this, [this, tab] { revealInFileManager(tab->path()); })
        ->setEnabled(hasPath);
    // VS Code's editor title context menu: the split commands and the new
    // window ones act on the selection when the clicked tab is part of it
    // (editorCommandsContext.ts resolveCommandsContext()).
    const QList<DocumentTab *> selected = group->isSelected(tab) ? group->selectedTabs() : QList<DocumentTab *>{tab};
    const auto split = [this, group, selected](SplitDirection direction) {
        return [this, group, selected, direction] {
            if (groups().contains(group))
                splitTabs(group, selected, direction);
        };
    };
    menu.addSeparator();
    menu.addAction(tr("Split Up"), this, split(SplitDirection::Up));
    menu.addAction(tr("Split Down"), this, split(SplitDirection::Down));
    menu.addAction(tr("Split Left"), this, split(SplitDirection::Left));
    menu.addAction(tr("Split Right"), this, split(SplitDirection::Right));
    menu.addSeparator();
    menu.addAction(tr("Move to New Window"), this, [this, selected] { moveTabsToNewWindow(selected); });
    menu.addAction(tr("Copy to New Window"), this,
                   [this, selected] { moveTabsToNewWindow(selected, std::nullopt, false, true); });
    menu.exec(globalPos);
}

void MainWindow::showItemContextMenu(EditorGroup *group, ItemTab *item, const QPoint &globalPos)
{
    // The document tab's menu without what is about a file (Copy Path,
    // Reveal, Close Saved) or would show the item twice (Copy to New Window).
    const int index = group->indexOfPage(item);
    QMenu menu(this);
    const QPointer<ItemTab> guard(item);
    const auto close = [this, group, guard](CloseScope scope) {
        return [this, group, guard, scope] {
            if (guard && groups().contains(group) && group->indexOfPage(guard) >= 0)
                closeTabs(group, group->indexOfPage(guard), scope);
        };
    };
    menu.addAction(tr("Close"), this, close(CloseScope::This));
    menu.addAction(tr("Close Others"), this, close(CloseScope::Others))->setEnabled(group->count() > 1);
    menu.addAction(tr("Close to the Right"), this, close(CloseScope::Right))->setEnabled(index < group->count() - 1);
    menu.addAction(tr("Close All"), this, close(CloseScope::All));
    menu.addSeparator();
    menu.addAction(tr("Show in Document"), this, [this, guard] {
        if (guard)
            showInDocument(guard);
    })->setEnabled(item->document() != nullptr);
    menu.addAction(tr("Copy Image"), this, [guard] {
        if (guard)
            QGuiApplication::clipboard()->setImage(guard->image());
    });
    // Split moves it: an item is shown once.
    const auto split = [this, group, guard](SplitDirection direction) {
        return [this, group, guard, direction] {
            if (guard && groups().contains(group) && group->indexOfPage(guard) >= 0)
                receiveItem(guard, addGroup(group, direction), -1);
        };
    };
    menu.addSeparator();
    menu.addAction(tr("Split Up"), this, split(SplitDirection::Up));
    menu.addAction(tr("Split Down"), this, split(SplitDirection::Down));
    menu.addAction(tr("Split Left"), this, split(SplitDirection::Left));
    menu.addAction(tr("Split Right"), this, split(SplitDirection::Right));
    menu.addSeparator();
    menu.addAction(tr("Move to New Window"), this, [this, guard] {
        if (guard)
            moveItemToNewWindow(guard);
    });
    menu.exec(globalPos);
}

MainWindow::ItemPlace MainWindow::itemPlace()
{
    const QString place = Settings::instance().text(key::figureClick);
    if (place == QLatin1String("tab"))
        return ItemPlace::Tab;
    if (place == QLatin1String("window"))
        return ItemPlace::Window;
    return ItemPlace::Floating;
}

ItemTab *MainWindow::openItem(DocumentTab *document, const ItemRequest &request)
{
    return openItem(document, request, itemPlace());
}

ItemTab *MainWindow::openItem(DocumentTab *document, const ItemRequest &request, ItemPlace place)
{
    EditorGroup *home = groupOf(document);
    if (!home)
        return nullptr;
    ItemTab *open = ItemTab::find(document, request);
    // (One in a floating view being closed is going.)
    if (FigureLightbox *box = FigureLightbox::of(open); box && box->isClosing())
        open = nullptr;
    if (open) {
        if (request.set)
            open->showPicture(request.index);
        revealItem(open);
        return open;
    }
    // Made for this window when it floats over it: sized for it (up to most
    // of it), not for a window of its own.
    QDialog *viewer = request.make ? request.make(place == ItemPlace::Floating ? this : nullptr) : nullptr;
    if (!viewer)
        return nullptr;
    auto *item = new ItemTab(document, request, viewer);
    switch (place) {
    case ItemPlace::Floating:
        showLightbox(item);
        break;
    case ItemPlace::Tab:
        placeBeside(item, home);
        break;
    case ItemPlace::Window: {
        // Over this window, as big as the item would like within most of the
        // screen.
        QSize size = item->preferredSize().expandedTo(QSize(480, 360));
        if (const QScreen *its = screen(); its && !its->availableGeometry().isEmpty())
            size = size.boundedTo(its->availableGeometry().size() * 0.8);
        QRect frame(QPoint(0, 0), size);
        frame.moveCenter(frameGeometry().center());
        item->makeWindow(frame.topLeft(), size);
        break;
    }
    }
    return item;
}

void MainWindow::placeBeside(ItemTab *item, EditorGroup *home)
{
    // Like an editor opened to the side: the group on the right, or a new one.
    EditorGroup *target = rightNeighbour(home);
    if (!target)
        target = addGroup(home, SplitDirection::Right);
    addItem(item, target, -1);
    target->setCurrentIndex(target->indexOfPage(item));
}

void MainWindow::showLightbox(ItemTab *item)
{
    if (m_lightbox)
        m_lightbox->dismiss();
    m_lightbox = new FigureLightbox(item, this);
    // Its commands are the figure's (lightboxTakes); its menus are out of
    // reach too.
    menuBar()->setEnabled(false);
    connect(m_lightbox, &FigureLightbox::closed, this, [this] {
        if (!lightbox())
            menuBar()->setEnabled(true);
    });
    connect(m_lightbox, &FigureLightbox::openAsTabRequested, this, &MainWindow::lightboxToTab);
    connect(m_lightbox, &FigureLightbox::openInWindowRequested, this, &MainWindow::lightboxToWindow);
}

FigureLightbox *MainWindow::lightbox() const
{
    return m_lightbox && !m_lightbox->isClosing() ? m_lightbox.data() : nullptr;
}

void MainWindow::lightboxToTab()
{
    FigureLightbox *box = lightbox();
    DocumentTab *document = box && box->item() ? box->item()->document() : nullptr;
    auto *owner = document ? qobject_cast<MainWindow *>(document->window()) : nullptr;
    EditorGroup *home = owner ? owner->groupOf(document) : nullptr;
    // (Without its document it is closing.)
    if (!home)
        return;
    owner->placeBeside(box->takeItem(), home);
}

void MainWindow::lightboxToWindow()
{
    FigureLightbox *box = lightbox();
    ItemTab *item = box ? box->item() : nullptr;
    if (!item)
        return;
    const QPoint at = item->mapToGlobal(QPoint(0, 0));
    const QSize size = item->size();
    box->takeItem();
    item->makeWindow(at, size);
}

EditorGroup *MainWindow::rightNeighbour(EditorGroup *group) const
{
    // Up the grid to the first row (a horizontal splitter) with a pane after
    // the group's; in that pane, the group nearest the group's top.
    for (QWidget *node = group; EvenSplitter *parent = splitterOf(node); node = parent) {
        const int at = parent->indexOf(node);
        if (parent->orientation() == Qt::Horizontal && at + 1 < parent->count()) {
            QList<EditorGroup *> candidates;
            collectGroups(parent->widget(at + 1), candidates);
            EditorGroup *best = candidates.value(0);
            const int top = group->mapTo(this, QPoint(0, 0)).y();
            for (EditorGroup *candidate : std::as_const(candidates)) {
                if (std::abs(candidate->mapTo(this, QPoint(0, 0)).y() - top)
                    < std::abs(best->mapTo(this, QPoint(0, 0)).y() - top))
                    best = candidate;
            }
            return best;
        }
        if (parent == m_root)
            break;
    }
    return nullptr;
}

void MainWindow::addItem(ItemTab *item, EditorGroup *group, int index)
{
    const int at = group->addPage(item, item->title(), index);
    group->setTabToolTip(at, plainToolTip(item->description(), 4096));
    connect(item, &ItemTab::titleChanged, this, [this, item] {
        EditorGroup *its = groupOfPage(item);
        if (!its)
            return;
        const int i = its->indexOfPage(item);
        its->setTabText(i, item->title());
        its->setTabToolTip(i, plainToolTip(item->description(), 4096));
        if (m_activeGroup && m_activeGroup->currentPage() == item)
            setWindowTitle(tr("%1 — %2").arg(item->title(), productName()));
    });
    connect(item, &ItemTab::closeRequested, this, [this, item] {
        if (EditorGroup *its = groupOfPage(item))
            closeTab(its, its->indexOfPage(item));
    });
}

void MainWindow::detachItem(ItemTab *item)
{
    EditorGroup *group = groupOfPage(item);
    if (!group)
        return;
    item->disconnect(this);
    {
        const QScopedValueRollback<bool> removing(m_removingTab, true);
        group->removeTab(group->indexOfPage(item));
    }
    removeGroupIfEmpty(group);
}

void MainWindow::closeItemsOf(const DocumentTab *tab)
{
    const QList<ItemTab *> items = ItemTab::all();
    for (ItemTab *item : items) {
        if (item->document() == tab)
            closeItem(item);
    }
}

void MainWindow::closeItem(ItemTab *item)
{
    if (FigureLightbox *box = FigureLightbox::of(item)) {
        box->dismiss();
        return;
    }
    if (item->isWindow()) {
        item->close();
        return;
    }
    auto *owner = qobject_cast<MainWindow *>(item->window());
    if (EditorGroup *group = owner ? owner->groupOfPage(item) : nullptr)
        owner->closeTab(group, group->indexOfPage(item));
    else
        item->deleteLater();
}

void MainWindow::revealItem(ItemTab *item)
{
    if (FigureLightbox *box = FigureLightbox::of(item)) {
        QWidget *owner = box->window();
        owner->setWindowState(owner->windowState() & ~Qt::WindowMinimized);
        owner->raise();
        owner->activateWindow();
        item->setFocus();
        return;
    }
    if (item->isWindow()) {
        item->setWindowState(item->windowState() & ~Qt::WindowMinimized);
        item->show();
        item->raise();
        item->activateWindow();
        return;
    }
    auto *owner = qobject_cast<MainWindow *>(item->window());
    EditorGroup *group = owner ? owner->groupOfPage(item) : nullptr;
    if (!group)
        return;
    group->setCurrentIndex(group->indexOfPage(item));
    if (!owner->isActiveWindow()) {
        owner->setWindowState(owner->windowState() & ~Qt::WindowMinimized);
        owner->raise();
    }
}

void MainWindow::showInDocument(ItemTab *item)
{
    DocumentTab *tab = item->document();
    auto *owner = tab ? qobject_cast<MainWindow *>(tab->window()) : nullptr;
    EditorGroup *group = owner ? owner->groupOf(tab) : nullptr;
    if (!group)
        return;
    owner->activateGroup(group);
    group->setCurrentIndex(group->indexOf(tab));
    if (!owner->isActiveWindow()) {
        owner->setWindowState(owner->windowState() & ~Qt::WindowMinimized);
        owner->raise();
        owner->activateWindow();
    }
    const auto [first, last] = item->lines();
    QTextDocument *doc = tab->document();
    if (first < 0 || first >= doc->blockCount())
        return;
    // Selected from its end back to its start, so that its top is what is
    // brought into view.
    const QTextBlock end = doc->findBlockByNumber(qMin(last, doc->blockCount() - 1));
    QTextCursor cursor(end);
    cursor.setPosition(end.position() + end.length() - 1);
    cursor.setPosition(doc->findBlockByNumber(first).position(), QTextCursor::KeepAnchor);
    TextView *view = tab->editor();
    view->setTextCursor(cursor);
    view->centerCursor();
    view->setFocus();
}

void MainWindow::moveItemToNewWindow(ItemTab *item, std::optional<QPoint> globalPos)
{
    if (!item || item->isWindow())
        return;
    // Where the tab's page was, as big; or under the pointer for a drag, on
    // the screen and no bigger than most of it (a page of a maximized window
    // is nearly as big as the screen).
    QPoint at = item->mapToGlobal(QPoint(0, 0));
    QSize size = item->isVisible() ? item->size() : QSize(800, 600);
    if (globalPos) {
        const QScreen *screen = QGuiApplication::screenAt(*globalPos);
        const QRect available = screen ? screen->availableGeometry() : QRect();
        if (!available.isEmpty())
            size = size.boundedTo(available.size() * 0.8);
        at = dragGeometry::newWindowPos(*globalPos, size, available);
    }
    if (auto *owner = qobject_cast<MainWindow *>(item->window()))
        owner->detachItem(item);
    item->makeWindow(at, size);
}

void MainWindow::receiveItem(ItemTab *item, EditorGroup *group, int index)
{
    if (!item || !group || !groups().contains(group))
        return;
    auto *source = qobject_cast<MainWindow *>(item->window());
    EditorGroup *from = source ? source->groupOfPage(item) : nullptr;
    if (!from)
        return;
    if (from == group) {
        const int old = group->indexOfPage(item);
        const int to = index < 0 ? group->count() - 1 : (index > old ? index - 1 : index);
        if (to != old)
            group->moveTab(old, to);
    } else {
        source->detachItem(item);
        addItem(item, group, index);
    }
    activateGroup(group);
    group->setCurrentIndex(group->indexOfPage(item));
    item->setFocus();
}

void MainWindow::revealInFileManager(const QString &path)
{
#ifdef Q_OS_WIN
    // The shell's own call, not a program named "explorer": CreateProcess
    // would look for one in the current folder (a document's) before
    // System32. Nothing of the path is parsed as options either.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool shown = false;
    const std::wstring native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
    if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(native.c_str())) {
        // No children: open the folder holding `item` and select it.
        shown = SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
        ILFree(item);
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    if (shown)
        return;
#endif
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    dragMoveEvent(event);
}

void MainWindow::dragMoveEvent(QDragMoveEvent *event)
{
    // Under a floating figure it would open out of sight, with the keys.
    if (lightbox()) {
        event->ignore();
        return;
    }
    // A tab dropped beside the groups (menu bar, outline) joins the active one.
    if (event->mimeData()->hasFormat(EditorGroup::tabMimeType())) {
        event->acceptProposedAction();
        return;
    }
    const auto urls = event->mimeData()->urls();
    if (std::any_of(urls.begin(), urls.end(), [](const QUrl &url) { return url.isLocalFile(); }))
        event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event)
{
    if (lightbox()) {
        event->ignore();
        return;
    }
    if (event->mimeData()->hasFormat(EditorGroup::tabMimeType())) {
        const bool copy = dragGeometry::isCopyOperation(event->modifiers());
        dropTabs(EditorGroup::tabsForMime(event->mimeData()), m_activeGroup, -1, SplitDirection::None, copy);
        event->setDropAction(copy ? Qt::CopyAction : Qt::MoveAction);
        event->accept();
        return;
    }
    const auto urls = event->mimeData()->urls();
    for (const QUrl &url : urls) {
        // file://host/share/x is another machine: not even a look (on Windows
        // that is an SMB login, which sends the user's password hash).
        if (url.isLocalFile() && url.host().isEmpty() && !md::isNetworkPath(url.toLocalFile()))
            openFile(url.toLocalFile());
    }
    event->acceptProposedAction();
}

void MainWindow::popupAboveCell(QMenu *menu, QWidget *cell)
{
    QPoint pos;
    if (statusBar()->isVisible()) {
        if (!cell->isVisible()) // Hidden for want of room: its entry is under "…".
            cell = m_moreStatus;
        pos = cell->mapToGlobal(QPoint(0, 0)) - QPoint(0, menu->sizeHint().height());
    } else {
        // No status bar: centre the menu under the tab strip.
        pos = m_activeGroup->mapToGlobal(QPoint((m_activeGroup->width() - menu->sizeHint().width()) / 2, 32));
    }
    menu->exec(pos);
}

void MainWindow::showIndentationMenu()
{
    DocumentTab *tab = currentTab();
    if (!tab)
        return;
    QMenu menu(this);
    const indentation::Settings current = tab->indentation();
    // VS Code's "Indent Using Spaces / Tabs": sizes 1 to 8, for this file only.
    for (const bool spaces : {true, false}) {
        QMenu *submenu = menu.addMenu(spaces ? tr("Indent Using Spaces") : tr("Indent Using Tabs"));
        for (int size = 1; size <= 8; ++size) {
            QAction *a = submenu->addAction(QString::number(size), this,
                                            [tab, size, spaces] { tab->setIndentation({size, spaces}); });
            a->setCheckable(true);
            a->setChecked(current.insertSpaces == spaces && current.tabSize == size);
        }
    }
    menu.addSeparator();
    menu.addAction(tr("Detect Indentation from Content"), this, [tab] { tab->detectIndentation(); });
    for (const bool spaces : {true, false}) {
        QAction *a = menu.addAction(spaces ? tr("Convert Indentation to Spaces") : tr("Convert Indentation to Tabs"),
                                    this, [tab, spaces] { tab->convertIndentation(spaces); });
        a->setEnabled(!tab->isReadOnly());
    }
    popupAboveCell(&menu, m_indentation);
}

void MainWindow::showLineEndingMenu()
{
    DocumentTab *tab = currentTab();
    if (!tab)
        return;
    QMenu menu(this);
    const auto add = [&](const QString &text, DocumentTab::LineEnding ending) {
        QAction *a = menu.addAction(text, this, [tab, ending] { tab->setLineEnding(ending); });
        a->setCheckable(true);
        a->setChecked(tab->lineEnding() == ending);
    };
    add(tr("Unix (LF)"), DocumentTab::LineEnding::LF);
    add(tr("Windows (CRLF)"), DocumentTab::LineEnding::CRLF);
    popupAboveCell(&menu, m_lineEnding);
}

bool MainWindow::reopenWithEncoding(DocumentTab *tab, const DocumentTab::Encoding &encoding)
{
    tab->file()->waitForSave();
    if (tab->isModified()) {
        QMessageBox box(QMessageBox::Warning, productName(),
                        tr("%1 has unsaved changes. Discard them and reopen with another encoding?")
                            .arg(tab->displayName()),
                        QMessageBox::Discard | QMessageBox::Cancel, this);
        box.button(QMessageBox::Discard)->setText(tr("&Discard"));
        box.setDefaultButton(QMessageBox::Cancel);
        makePlainText(box); // Names the file.
        if (box.exec() != QMessageBox::Discard)
            return false;
        tab->document()->setModified(false);
    }
    if (!tab->reopenWithEncoding(encoding)) {
        plainWarning(this, tr("Reopen with Encoding"), tab->errorString());
        return false;
    }
    return true;
}

void MainWindow::showEncodingMenu()
{
    DocumentTab *tab = currentTab();
    if (!tab)
        return;
    QMenu menu(this);
    QMenu *reopen = menu.addMenu(tr("Reopen with Encoding"));
    reopen->setEnabled(!tab->path().isEmpty());
    QMenu *save = menu.addMenu(tr("Save with Encoding"));
    const auto fill = [&](QMenu *parent, const QList<encoding::Entry> &entries, bool checkable) {
        for (const encoding::Entry &entry : entries) {
            const QString name = entry.name;
            QAction *a = parent->addAction(entry.label);
            if (checkable) {
                connect(a, &QAction::triggered, this, [tab, name] { tab->setEncoding(name); });
                a->setCheckable(true);
                a->setChecked(tab->encoding() == name);
            } else {
                connect(a, &QAction::triggered, this, [this, tab, name] { reopenWithEncoding(tab, name); });
            }
        }
    };
    for (QMenu *target : {reopen, save}) {
        const bool checkable = target == save;
        bool first = true;
        for (const auto &group : encoding::curatedGroups()) {
            if (!first)
                target->addSeparator();
            first = false;
            fill(target, group, checkable);
        }
        // Every other codec: a long list that the menu scrolls.
        if (const auto others = encoding::otherEntries(); !others.isEmpty()) {
            target->addSeparator();
            fill(target->addMenu(tr("More…")), others, checkable);
        }
    }
    popupAboveCell(&menu, m_encoding);
}

void MainWindow::showLanguageMenu()
{
    DocumentTab *tab = currentTab();
    if (!tab)
        return;
    QMenu menu(this);
    const QString current = tab->definitionName();
    const auto add = [&](QMenu *parent, const QString &text, const QString &name) {
        QAction *a = parent->addAction(text, this, [tab, name] { tab->setLanguage(name); });
        a->setCheckable(true);
        a->setChecked(current == name);
    };
    add(&menu, tr("Plain Text"), QString());
    menu.addSeparator();

    // About 600 definitions, sorted by locale once rather than on every open.
    struct Language
    {
        QString text;
        QString name;
    };
    static const std::map<QString, QList<Language>> sections = [] {
        std::map<QString, QList<Language>> result;
        for (const auto &def : theme::syntaxRepository().definitions()) {
            if (!def.isHidden())
                result[def.translatedSection()].append({def.translatedName(), def.name()});
        }
        for (auto &[section, languages] : result) {
            std::sort(languages.begin(), languages.end(),
                      [](const Language &a, const Language &b) { return a.text.localeAwareCompare(b.text) < 0; });
        }
        return result;
    }();
    for (const auto &[section, languages] : sections) {
        QMenu *submenu = menu.addMenu(section.isEmpty() ? tr("Other") : section);
        for (const Language &language : languages)
            add(submenu, language.text, language.name);
    }
    popupAboveCell(&menu, m_language);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // Closing the last window quits; a single window among several only asks
    // about its own tabs.
    auto &session = SessionManager::instance();
    bool sync = false;
    if (!session.isQuitting()) {
        if (session.isLastWindow(this)) {
            if (!session.prepareQuit()) {
                event->ignore();
                return;
            }
        } else {
            // Once per document, and not for one still shown in another window.
            const QList<DocumentTab *> closing = tabs();
            QSet<const TextFile *> asked;
            for (DocumentTab *tab : closing) {
                tab->file()->takeCellText();
                const QList<DocumentTab *> others = tab->otherViews();
                const bool elsewhere = std::any_of(others.begin(), others.end(),
                                                   [&](DocumentTab *other) { return !closing.contains(other); });
                // (One shown elsewhere goes on saving there, and reports there.)
                if (elsewhere || asked.contains(tab->file()))
                    continue;
                asked.insert(tab->file());
                // As closing a tab: a save that fails now has asked already.
                if (tab->file()->isSaving() && !tab->file()->waitForSave()) {
                    event->ignore();
                    return;
                }
                if (!confirmDiscard(tab)) {
                    event->ignore();
                    return;
                }
            }
            for (DocumentTab *tab : closing)
                tab->setClosing();
            sync = true;
        }
    }
    // Pictures and tables of its documents shown in windows of their own or
    // in other windows go with them (those in this window go with it).
    const QList<DocumentTab *> going = tabs();
    const QList<ItemTab *> items = ItemTab::all();
    for (ItemTab *item : items) {
        if (going.contains(item->document()) && item->window() != this)
            closeItem(item);
    }
    session.unregisterWindow(this);
    // The other windows' session, without this one's discarded backups. Not
    // for the last window: prepareQuit() already wrote the final session.
    if (sync)
        session.sync();
    event->accept();
}

bool MainWindow::event(QEvent *event)
{
    if (event->type() == QEvent::WindowDeactivate && m_autoSaveMode == QLatin1String("onFocusChange"))
        autoSaveAll();
    // Like VS Code's TextFileEditorTracker: look at the disk again on return,
    // in case a change notification was missed.
    if (event->type() == QEvent::WindowActivate) {
        TextFile::checkAllOnDisk();
        ReadingLayouts::refreshAll();
    }
    return QMainWindow::event(event);
}

QTimer *MainWindow::autoSaveTimer(DocumentTab *tab) const
{
    return tab->findChild<QTimer *>(QStringLiteral("autoSave"), Qt::FindDirectChildrenOnly);
}

void MainWindow::autoSave(DocumentTab *tab)
{
    tab->file()->takeCellText();
    if (!tab->isModified() || tab->path().isEmpty() || SessionManager::instance().isQuitting())
        return;
    if (tab->file()->saveInBackground(tab, TextFile::SaveMode::Automatic))
        return;
    if (!tab->save(tab->path())) {
        showAutoSaveFailure(statusBar(), tab);
        return;
    }
    updateTabTitle(tab);
}

void MainWindow::autoSaveAll()
{
    for (DocumentTab *tab : tabs())
        autoSave(tab);
}

void MainWindow::applyAutoSave()
{
    m_autoSaveMode = Settings::instance().text(key::autoSave);
    const QString &mode = m_autoSaveMode;
    for (DocumentTab *tab : tabs()) {
        QTimer *timer = autoSaveTimer(tab);
        if (!timer)
            continue;
        if (mode != QLatin1String("afterDelay"))
            timer->stop();
        else if (tab->isModified() && !tab->path().isEmpty())
            timer->start();
    }
}

void MainWindow::detachTab(DocumentTab *tab)
{
    EditorGroup *group = groupOf(tab);
    if (!group)
        return;
    tab->file()->takeCellText(); // (The box ends as the tab is moved.)
    tab->disconnect(this);
    tab->disconnect(&SessionManager::instance());
    tab->setItemHandler({});
    if (QTimer *timer = autoSaveTimer(tab))
        timer->disconnect(this);
    {
        const QScopedValueRollback<bool> removing(m_removingTab, true);
        group->removeTab(group->indexOf(tab));
    }
    removeGroupIfEmpty(group);
}

void MainWindow::receiveTab(DocumentTab *tab, EditorGroup *group, int index)
{
    if (!tab || !group || !groups().contains(group))
        return;
    // The tab's window is the top-level ancestor: the window it lives in.
    auto *source = qobject_cast<MainWindow *>(tab->window());
    EditorGroup *from = source ? source->groupOf(tab) : nullptr;
    if (!from)
        return;

    if (from == group) {
        const int old = group->indexOf(tab);
        const int to = index < 0 ? group->count() - 1 : (index > old ? index - 1 : index);
        if (to != old)
            group->moveTab(old, to);
        activateGroup(group);
        group->setCurrentIndex(group->indexOf(tab));
        return;
    }
    source->detachTab(tab);
    addTab(tab, group, index);
    // Only a drag-out empties a window this way, so no unsaved-changes prompt.
    if (source != this)
        source->closeIfNoTabs(true);
}

DocumentTab *MainWindow::copyTab(DocumentTab *tab, EditorGroup *group, int index)
{
    if (!tab || !group || !groups().contains(group))
        return nullptr;
    // A group shows a file once (editorGroupView.ts doOpenEditor() finds the
    // existing editor): copying there only brings it forward.
    for (int i = 0; i < group->count(); ++i) {
        if (group->tab(i) && group->tab(i)->file() == tab->file()) {
            activateGroup(group);
            group->setCurrentIndex(i);
            return group->tab(i);
        }
    }
    DocumentTab *copy = tab->openAnotherView();
    addTab(copy, group, index);
    return copy;
}

void MainWindow::dropTabs(const QList<DocumentTab *> &tabs, EditorGroup *target, int index, SplitDirection split,
                          bool copy)
{
    if (tabs.isEmpty() || !target || !groups().contains(target))
        return;
    auto *source = qobject_cast<MainWindow *>(tabs.constFirst()->window());
    EditorGroup *from = source ? source->groupOf(tabs.constFirst()) : nullptr;
    if (!from)
        return;
    // editorDropTarget.ts onDragOver(): a group's only tab cannot be moved
    // onto that group's own body.
    if (!copy && split != SplitDirection::None && from == target && from->count() < 2)
        return;
    EditorGroup *group = split == SplitDirection::None ? target : addGroup(target, split);
    // Within their own group tabs only move (editorTabsControl.ts
    // isMoveOperation()).
    if (from == group)
        copy = false;
    // handleDrop(): onto the source group's own body nothing happens.
    if (split == SplitDirection::None && index < 0 && from == group && !copy)
        return;
    QPointer<EditorGroup> guard(group);
    DocumentTab *last = nullptr;
    for (DocumentTab *tab : tabs) {
        if (!guard)
            break;
        if (copy) {
            last = copyTab(tab, group, index);
        } else if (DocumentTab *existing = [&]() -> DocumentTab * {
                       for (int i = 0; i < group->count(); ++i) {
                           if (group->tab(i) && group->tab(i) != tab && group->tab(i)->file() == tab->file())
                               return group->tab(i);
                       }
                       return nullptr;
                   }()) {
            // Moving a file onto a group that already shows it leaves one
            // tab there (editorGroupView.ts doMoveEditorAcrossGroups() opens
            // the existing editor and closes the moved one).
            if (auto *owner = qobject_cast<MainWindow *>(tab->window())) {
                if (EditorGroup *its = owner->groupOf(tab))
                    owner->closeTab(its, its->indexOf(tab), owner != this);
            }
            last = existing;
        } else {
            receiveTab(tab, group, index);
            last = tab;
        }
        // The next one goes after it (editorGroupView.ts moveEditors()).
        if (index >= 0 && last && guard && group->indexOf(last) >= 0)
            index = group->indexOf(last) + 1;
    }
    if (guard && last && group->indexOf(last) >= 0) {
        activateGroup(group);
        group->setCurrentIndex(group->indexOf(last));
        last->editor()->setFocus();
    }
}

void MainWindow::moveTabToNewWindow(DocumentTab *tab, std::optional<QPoint> globalPos, bool closeIfEmpty)
{
    moveTabsToNewWindow({tab}, globalPos, closeIfEmpty);
}

MainWindow *MainWindow::moveTabsToNewWindow(const QList<DocumentTab *> &tabs, std::optional<QPoint> globalPos,
                                            bool closeIfEmpty, bool copy)
{
    QList<DocumentTab *> mine;
    for (DocumentTab *tab : tabs) {
        if (tab && groupOf(tab))
            mine.append(tab);
    }
    if (mine.isEmpty())
        return nullptr;
    auto *window = new MainWindow;
    window->setAttribute(Qt::WA_DeleteOnClose);
    // editorActions.ts Move / CopyEditorToNewWindowAction.
    for (DocumentTab *tab : std::as_const(mine)) {
        if (copy) {
            window->adoptTab(tab->openAnotherView());
        } else {
            detachTab(tab);
            window->adoptTab(tab);
        }
    }
    if (globalPos) {
        const QScreen *screen = QGuiApplication::screenAt(*globalPos);
        window->move(dragGeometry::newWindowPos(*globalPos, window->size(), screen ? screen->availableGeometry() : QRect()));
    }
    window->show();
    // A move is no close: the preference for the last tab doesn't apply, and
    // the window goes only when asked (a tab dragged out), as before it.
    if (!copy && closeIfEmpty)
        closeIfNoTabs(true);
    return window;
}

void MainWindow::setViewMode(DocumentTab::ViewMode mode, bool locked)
{
    if (auto *tab = currentTab()) {
        // The lock first: a locked Visual Editor shows its columns, if wished,
        // as it comes.
        if (mode == DocumentTab::ViewMode::Visual)
            tab->setVisualLocked(locked);
        tab->setViewMode(mode);
    }
    updateModeControls();
}

void MainWindow::zoom(int steps)
{
    // The floating item, over the document.
    if (FigureLightbox *box = lightbox(); box && box->item()) {
        box->item()->zoom(steps);
        return;
    }
    // Only the half in use (see DocumentTab::zoom); 0 is back to the default.
    if (auto *tab = currentTab()) {
        if (steps == 0)
            tab->resetZoom();
        else
            tab->zoomBy(steps);
    } else if (auto *item = m_activeGroup ? qobject_cast<ItemTab *>(m_activeGroup->currentPage()) : nullptr) {
        // An item tab's viewer zooms as its own buttons do.
        item->zoom(steps);
    }
}

void MainWindow::showZoomPopup()
{
    DocumentTab *tab = currentTab();
    if (!tab)
        return;
    const QString half = !tab->showsBothHalves() ? QString()
                         : tab->zoomsVisual() ? tr("Visual")
                                                              : tr("Source");
    showAbove(new ZoomPopup(tab, half, this), m_zoom, statusBar());
}

void MainWindow::goToLine()
{
    if (auto *tab = currentTab())
        tab->showGoToLine();
}

void MainWindow::showPreferences(const QString &page)
{
    PreferencesDialog::showPage(this, page);
}

void MainWindow::onSettingChanged(const QString &changedKey)
{
    if (changedKey.startsWith(QLatin1String(key::shortcutsGroup))) {
        const QString id = changedKey.mid(int(qstrlen(key::shortcutsGroup)));
        if (QAction *a = action(id))
            a->setShortcuts(shortcutsFor(id));
        return;
    }
    Settings &settings = Settings::instance();
    if (changedKey == QLatin1String(key::outline)) {
        // Another window's toggle is remembered for new windows only.
        if (outlineToggleOrigin && outlineToggleOrigin != this)
            return;
        m_outlineAction->setChecked(settings.flag(key::outline));
        updateOutlineVisibility();
    } else if (changedKey == QLatin1String(key::wordWrap)) {
        m_wrapAction->setChecked(settings.flag(key::wordWrap));
    } else if (changedKey == QLatin1String(key::autoSave)) {
        applyAutoSave();
    } else if (changedKey == QLatin1String(key::rememberRecent)) {
        m_recentMenu->menuAction()->setVisible(settings.flag(key::rememberRecent));
    } else if (changedKey == QLatin1String(key::statusBar)) {
        m_statusBarAction->setChecked(settings.flag(key::statusBar));
        statusBar()->setVisible(settings.flag(key::statusBar));
    }
}

void MainWindow::fillRecentMenu()
{
    m_recentMenu->clear();
    const QStringList files = Settings::instance().recentFiles();
    for (const QString &path : files) {
        m_recentMenu->addAction(QDir::toNativeSeparators(path), this, [this, path] { openFile(path); });
    }
    if (files.isEmpty()) {
        m_recentMenu->addAction(tr("No Recent Files"))->setEnabled(false);
        return;
    }
    m_recentMenu->addSeparator();
    m_recentMenu->addAction(tr("Clear Recently Opened"), this, [] { Settings::instance().clearRecentFiles(); });
}

void MainWindow::onCurrentTabChanged()
{
    DocumentTab *tab = currentTab();
    // Not for a tab that was just closed or moved away: its changes were discarded.
    if (m_previousTab && m_previousTab != tab && groupOf(m_previousTab)
        && m_autoSaveMode == QLatin1String("onFocusChange"))
        autoSave(m_previousTab);
    m_previousTab = tab;
    if (tab)
        updateTabTitle(tab);
    else if (auto *item = m_activeGroup ? qobject_cast<ItemTab *>(m_activeGroup->currentPage()) : nullptr)
        setWindowTitle(tr("%1 — %2").arg(item->title(), productName()));
    else
        setWindowTitle(productName());
    updateStatus();
    // Visibility first: a hidden outline is not built.
    updateOutlineVisibility();
    updateOutline();
    updateModeControls();
}

void MainWindow::updateTabTitle(DocumentTab *tab)
{
    EditorGroup *group = groupOf(tab);
    if (!group)
        return;
    const int index = group->indexOf(tab);
    // VS Code marks an editor whose file was deleted on disk.
    QString name = tab->file()->isOrphaned() ? tr("%1 (deleted)").arg(tab->displayName()) : tab->displayName();
    if (tab->file()->isSaving())
        name = tr("%1 (saving…)").arg(name);
    group->setTabText(index, tab->isModified() ? QStringLiteral("● ") + name : name);
    group->setTabToolTip(index, tab->path().isEmpty() ? QString() : plainToolTip(QDir::toNativeSeparators(tab->path()), 4096));
    if (tab == currentTab())
        setWindowTitle(tr("%1 — %2").arg(name, productName()));
}

void MainWindow::updateStatus()
{
    DocumentTab *tab = currentTab();
    // Scroll | Columns shows for every file (other files always have the
    // choice). Where a Markdown tab has none it is greyed, not hidden, so
    // the mode buttons before it stay in place.
    const bool modes = tab && tab->hasVisualView();
    m_modeSwitch->setVisible(modes);
    m_viewSwitch->setVisible(tab != nullptr);
    m_viewSwitch->setEnabled(tab && tab->canShowColumns());
    static_cast<StatusGroup *>(m_viewSwitch)->setDivider(modes);
    m_columnsAction->setEnabled(tab && tab->canShowColumns());
    m_columnsAction->setChecked(tab && tab->showsColumns());
    if (!tab) {
        // With no file open the columns (and their dividers) are hidden.
        m_statusCells.clear();
        fitStatusBar();
        return;
    }
    m_scrollButton->setChecked(!tab->showsColumns());
    m_columnsButton->setChecked(tab->showsColumns());
    const TextView *editor = tab->editor();
    // (The caret as numbers: a QTextCursor placed in a very long line costs a
    // pass over the line after every edit.)
    const TextView::CaretRange caret = editor->primaryCaret();
    const QTextBlock block = editor->document()->findBlock(caret.position);
    QString position = tr("Ln %1, Col %2").arg(block.blockNumber() + 1).arg(caret.position - block.position() + 1);
    if (editor->cursorCount() > 1)
        position += u' ' + tr("(%1 selections)").arg(editor->cursorCount());
    else if (caret.hasSelection())
        position += u' ' + tr("(%1 selected)").arg(caret.end() - caret.start());
    // In columns: the source lines on screen. View Only shows them instead of
    // the caret's place (which shows until a large document's first parse
    // makes the columns), and nothing about editing the file.
    const auto [first, last] = tab->readLineRange();
    const bool ranged = tab->showsColumns() && first >= 0;
    if (ranged)
        m_range->setText(tr("Lines %1–%2 of %3").arg(first + 1).arg(last + 1).arg(tab->document()->blockCount()));
    const bool reading = tab->isReadMode() && tab->isReadOnly();
    m_statusCells = {m_zoom};
    if (ranged)
        m_statusCells << m_range;
    if (!(reading && ranged))
        m_statusCells << m_position;
    if (!reading)
        m_statusCells << m_indentation << m_lineEnding << m_encoding;
    m_statusCells << m_language;
    m_position->setText(position);
    m_indentation->setText(tab->indentation().insertSpaces ? tr("Spaces: %1").arg(tab->indentation().tabSize)
                                                           : tr("Tab Size: %1").arg(tab->indentation().tabSize));
    m_zoom->setText(QStringLiteral("%1%").arg(tab->zoom()));
    m_zoom->setToolTip(!tab->showsBothHalves() ? tr("Zoom") : tab->zoomsVisual() ? tr("Visual zoom")
                                                                                                 : tr("Source zoom"));
    m_lineEnding->setText(tab->lineEnding() == DocumentTab::LineEnding::CRLF ? tr("Windows (CRLF)")
                                                                             : tr("Unix (LF)"));
    m_encoding->setText(tab->encodingName());
    m_language->setText(tab->languageName());
    fitStatusBar();
}

// Shows the status bar's cells that fit its width, each whole. In a narrow
// window the least needed go first, and "…" lists them (showMoreStatusMenu):
// squeezed together, as the layout would have it, none could be read. The
// view buttons and the zoom always stay.
void MainWindow::fitStatusBar()
{
    if (!m_moreStatus)
        return;
    int spacing = 0;
    int room = statusBar()->contentsRect().width();
    if (const QLayout *layout = statusBar()->layout()) {
        for (const QHBoxLayout *row : layout->findChildren<QHBoxLayout *>())
            spacing = qMax(spacing, row->spacing());
    }
    const auto widthOf = [&](const QWidget *widget) { return widget->sizeHint().width() + spacing; };
    int fixed = 2; // The row's own left edge.
    // (Qt hides the grip of a maximized window.)
    const QWidget *grip = statusBar()->findChild<QSizeGrip *>();
    for (const QWidget *widget : {static_cast<const QWidget *>(m_modeSwitch), static_cast<const QWidget *>(m_viewSwitch), grip}) {
        if (widget && widget->isVisibleTo(statusBar()))
            fixed += widthOf(widget);
    }
    room -= fixed;
    const auto cellWidth = [&](const QLabel *cell) {
        const int width = widthOf(cell);
        // (With room to grow, or the others would come and go as the caret moves.)
        return cell != m_position ? width
                                  : qMax(width, cell->fontMetrics().horizontalAdvance(tr("Ln %1, Col %2").arg(9999).arg(999))
                                                    + 20 + spacing);
    };
    int needed = 0;
    for (const QLabel *cell : std::as_const(m_statusCells))
        needed += cellWidth(cell);
    QList<QLabel *> shown = m_statusCells;
    bool more = false;
    for (QLabel *cell : {m_indentation, m_lineEnding, m_encoding, m_language, m_position, m_range}) {
        if (needed <= room)
            break;
        if (!shown.removeOne(cell))
            continue;
        if (!more)
            needed += widthOf(m_moreStatus);
        more = true;
        needed -= cellWidth(cell);
    }
    // The first cell shown has no line on its left. Scroll | Columns, before
    // the cells, has one only after the mode buttons (StatusGroup).
    bool leading = !m_viewSwitch->isVisibleTo(statusBar());
    for (QLabel *cell : {m_zoom, m_range, m_position, m_indentation, m_lineEnding, m_encoding, m_language}) {
        const bool show = shown.contains(cell);
        if (show) {
            static_cast<StatusCell *>(cell)->setDivider(!leading);
            leading = false;
        }
        if (cell->isVisibleTo(statusBar()) != show)
            cell->setVisible(show);
    }
    if (m_moreStatus->isVisibleTo(statusBar()) != more)
        m_moreStatus->setVisible(more);
}

// The cells hidden for want of room, by their text: one that opens a menu in
// the bar opens it from here too.
void MainWindow::showMoreStatusMenu()
{
    QMenu menu(this);
    const QPointer<DocumentTab> tab = currentTab();
    std::function<void()> chosen;
    const auto add = [&](QLabel *cell, std::function<void()> handler) {
        if (!m_statusCells.contains(cell) || cell->isVisibleTo(statusBar()))
            return;
        // (An & in a name is no shortcut.)
        QAction *a = menu.addAction(QString(cell->text()).replace(u'&', QLatin1String("&&")));
        a->setEnabled(bool(handler));
        connect(a, &QAction::triggered, this, [&chosen, handler] { chosen = handler; });
    };
    add(m_range, {});
    add(m_position, {});
    add(m_indentation, [this] { showIndentationMenu(); });
    add(m_lineEnding, [this] { showLineEndingMenu(); });
    add(m_encoding, [this] { showEncodingMenu(); });
    add(m_language, [this] { showLanguageMenu(); });
    popupAboveCell(&menu, m_moreStatus);
    // (Another file may have opened meanwhile: the entries were not its own.)
    if (chosen && tab && tab == currentTab())
        chosen();
}

void MainWindow::updateOutline()
{
    m_outlineTimer->stop();
    DocumentTab *tab = currentTab();
    TextFile *file = tab && tab->isMarkdown() ? tab->file() : nullptr;
    if (!file) {
        clearOutline();
        return;
    }
    // Hidden: built when shown (updateOutlineVisibility). Unchanged, as
    // after switching back to the tab it was built for: kept.
    if (m_outlineDock->isHidden() || (m_outlineFile == file && m_outlineSerial == file->changeSerial()))
        return;
    if (const OutlineSnapshot *cached = availableOutline(file)) {
        showOutline(file, *cached);
        return;
    }
    if (file->document()->characterCount() > outlineThreadChars) {
        // The old outline stays while the same file is parsed again; another
        // file's does not.
        if (m_outlineFile != file)
            clearOutline();
        startOutlineJob(tab);
        return;
    }
    showOutline(file, outlineOf(tab));
}

const OutlineSnapshot &MainWindow::outlineOf(DocumentTab *tab)
{
    TextFile *file = tab->file();
    if (const OutlineSnapshot *cached = availableOutline(file))
        return *cached;
    ++m_outlineParses;
    return cacheOutline(file, {file->changeSerial(), parseHeadings(tab->text())});
}

const OutlineSnapshot *MainWindow::availableOutline(TextFile *file)
{
    const auto it = m_outlineCache.constFind(file);
    // The pointer is null for a file that closed and whose address was reused.
    if (it != m_outlineCache.constEnd() && it->file == file && it->snapshot.serial == file->changeSerial())
        return &it->snapshot;

    // Visual may already have parsed this edit. In Source the model can be
    // absent or behind, in which case the usual outline parser takes over.
    if (const auto *model = file->existingMarkdownModel()) {
        if (const auto *headings = model->currentHeadings())
            return &cacheOutline(file, {file->changeSerial(), copyHeadings(*headings)});
    }
    return nullptr;
}

const OutlineSnapshot &MainWindow::cacheOutline(TextFile *file, const OutlineSnapshot &snapshot)
{
    for (auto it = m_outlineCache.begin(); it != m_outlineCache.end();) {
        if (it->file)
            ++it;
        else
            it = m_outlineCache.erase(it);
    }
    CachedOutline &entry = m_outlineCache[file];
    entry.file = file;
    entry.snapshot = snapshot;
    return entry.snapshot;
}

void MainWindow::showOutline(TextFile *file, const OutlineSnapshot &snapshot)
{
    const bool sameFile = (file == m_outlineFile);
    m_outlineFile = file;
    m_outlineSerial = snapshot.serial;
    if (sameFile && snapshot.headings == m_outlineShown)
        return;

    struct OutlineNode
    {
        int level = 0;
        QString text;
        int line = 0;
        QList<int> children;
    };
    // Nest each heading under the nearest previous heading of lower level.
    QList<OutlineNode> pool;
    pool.reserve(snapshot.headings.size());
    QList<int> roots;
    QList<int> stack;
    for (const OutlineHeading &heading : snapshot.headings) {
        while (!stack.isEmpty() && pool[stack.last()].level >= heading.level)
            stack.removeLast();
        const int idx = int(pool.size());
        pool.append({heading.level, heading.text, heading.line, {}});
        if (stack.isEmpty())
            roots.append(idx);
        else
            pool[stack.last()].children.append(idx);
        stack.append(idx);
    }

    auto createNode = [&](int idx, auto &&self) -> QTreeWidgetItem * {
        const OutlineNode &node = pool[idx];
        auto *item = new QTreeWidgetItem();
        item->setText(0, node.text);
        item->setData(0, outlineLineRole, node.line);
        item->setData(0, outlineLevelRole, node.level);
        for (const int childIdx : node.children)
            item->addChild(self(childIdx, self));
        item->setExpanded(true);
        return item;
    };

    auto syncChildren = [&](QTreeWidgetItem *parent, const QList<int> &indices, auto &&self) -> void {
        const int oldCount = parent->childCount();
        const int newCount = int(indices.size());
        const auto matches = [&](QTreeWidgetItem *item, const OutlineNode &node) {
            return item->data(0, outlineLevelRole).toInt() == node.level && item->text(0) == node.text;
        };
        int prefix = 0;
        while (prefix < oldCount && prefix < newCount && matches(parent->child(prefix), pool[indices[prefix]]))
            ++prefix;
        int oldEnd = oldCount;
        int newEnd = newCount;
        while (oldEnd > prefix && newEnd > prefix && matches(parent->child(oldEnd - 1), pool[indices[newEnd - 1]])) {
            --oldEnd;
            --newEnd;
        }
        auto updateItem = [&](QTreeWidgetItem *item, const OutlineNode &node) {
            if (item->text(0) != node.text)
                item->setText(0, node.text);
            if (item->data(0, outlineLineRole).toInt() != node.line)
                item->setData(0, outlineLineRole, node.line);
            if (item->data(0, outlineLevelRole).toInt() != node.level)
                item->setData(0, outlineLevelRole, node.level);
            self(item, node.children, self);
        };
        for (int i = 0; i < prefix; ++i)
            updateItem(parent->child(i), pool[indices[i]]);
        const int oldMid = oldEnd - prefix;
        const int newMid = newEnd - prefix;
        const int commonMid = qMin(oldMid, newMid);
        for (int i = 0; i < commonMid; ++i)
            updateItem(parent->child(prefix + i), pool[indices[prefix + i]]);
        for (int i = oldMid - 1; i >= commonMid; --i)
            delete parent->takeChild(prefix + i);
        for (int i = commonMid; i < newMid; ++i)
            parent->insertChild(prefix + i, createNode(indices[prefix + i], createNode));
        for (int i = 0; i < newCount - newEnd; ++i)
            updateItem(parent->child(newEnd + i), pool[indices[newEnd + i]]);
    };

    const int vScroll = sameFile ? m_outline->verticalScrollBar()->value() : 0;
    const int hScroll = sameFile ? m_outline->horizontalScrollBar()->value() : 0;
    m_outline->setUpdatesEnabled(false);
    if (!sameFile) {
        m_outline->clear();
        m_outlineCollapsed = false;
    }
    syncChildren(m_outline->invisibleRootItem(), roots, syncChildren);
    m_outlineShown = snapshot.headings;
    m_outline->setUpdatesEnabled(true);
    m_outline->verticalScrollBar()->setValue(vScroll);
    m_outline->horizontalScrollBar()->setValue(hScroll);
}

void MainWindow::clearOutline()
{
    m_outline->clear();
    m_outlineShown.clear();
    m_outlineCollapsed = false;
    m_outlineFile = nullptr;
}

void MainWindow::startOutlineJob(DocumentTab *tab)
{
    if (m_outlineJobRunning) {
        m_outlineJobSkipped = true;
        return;
    }
    m_outlineJobRunning = true;
    m_outlineJobSkipped = false;
    m_outlineJobFile = tab->file();
    ++m_outlineParses;
    // The text is copied here, no more; QPromise is not copyable, the pool
    // function must be.
    auto promise = std::make_shared<QPromise<OutlineSnapshot>>();
    promise->start();
    m_outlineWatcher->setFuture(promise->future());
    QThreadPool::globalInstance()->start(
        [promise, serial = tab->file()->changeSerial(), text = tab->file()->rawText()]() mutable {
            text.replace(QChar::ParagraphSeparator, u'\n');
            promise->addResult(OutlineSnapshot{serial, parseHeadings(text)});
            promise->finish();
        },
        5);
}

void MainWindow::finishOutlineJob()
{
    m_outlineJobRunning = false;
    TextFile *file = m_outlineJobFile;
    m_outlineJobFile = nullptr;
    if (file) {
        const OutlineSnapshot snapshot = m_outlineWatcher->result();
        cacheOutline(file, snapshot);
        DocumentTab *tab = currentTab();
        // Shown even when edits have made it a little old: newer than what is
        // there. The timer (or the skipped request) builds the next one.
        if (tab && tab->file() == file && tab->isMarkdown() && !m_outlineDock->isHidden())
            showOutline(file, snapshot);
    }
    if (m_outlineJobSkipped) {
        m_outlineJobSkipped = false;
        updateOutline();
    }
}

void MainWindow::setOutlineShown(bool on)
{
    m_outlineAction->setChecked(on);
    updateOutlineVisibility();
    const QScopedValueRollback<const MainWindow *> origin(outlineToggleOrigin, this);
    Settings::instance().setValue(key::outline, on);
}

void MainWindow::updateOutlineVisibility()
{
    DocumentTab *tab = currentTab();
    const bool show = m_outlineAction->isChecked() && tab && tab->isMarkdown();
    const bool wasHidden = m_outlineDock->isHidden();
    m_outlineDock->setVisible(show);
    if (show && wasHidden)
        updateOutline();
}

void MainWindow::openLink(DocumentTab *tab, const QString &url)
{
    if (url.startsWith(u'#')) {
        // In-document anchors: headings by GitHub slug, footnotes by label.
        const QString anchor = QUrl::fromPercentEncoding(url.mid(1).toUtf8());
        const auto slugOf = [](const QString &text) {
            const QByteArray utf8 = text.toUtf8();
            const rust::String slug = core::heading_slug(rust::Str(utf8.constData(), utf8.size()));
            return QString::fromUtf8(slug.data(), slug.size());
        };
        int line = -1;
        if (anchor.startsWith(QLatin1String("fn-"))) {
            const QStringList lines = tab->text().split(u'\n');
            for (int i = 0; i < lines.size() && line < 0; ++i) {
                if (lines[i].startsWith(QLatin1String("[^"))
                    && slugOf(lines[i].section(u']', 0, 0).mid(2).toLower()) == anchor.mid(3))
                    line = i + 1;
            }
        } else {
            QHash<QString, int> seen;
            for (const OutlineHeading &heading : outlineOf(tab).headings) {
                QString slug = slugOf(heading.text);
                const int n = seen[slug]++;
                if (n > 0)
                    slug += u'-' + QString::number(n);
                if (slug == anchor) {
                    line = heading.line;
                    break;
                }
            }
        }
        if (line > 0)
            tab->editor()->scrollToLine(line - 1);
        return;
    }

    const QUrl target(url);
    const QString scheme = target.scheme().toLower();
    if (scheme == QLatin1String("http") || scheme == QLatin1String("https") || scheme == QLatin1String("mailto")) {
        // Always ask before leaving the app, like VS Code's trusted-domain prompt.
        QMessageBox box(QMessageBox::Information, productName(),
                        tr("Do you want %1 to open the external website?").arg(productName()), QMessageBox::NoButton,
                        this);
        // The site on a line of its own, whole, under the question: a long
        // address shortened in the middle could hide it
        // ("https://bank.example\u2215login…@evil.example/…" goes to
        // evil.example). Invisible characters spelled out, as in the launch
        // prompt, and a name in other scripts that can look like a familiar
        // one ("аpple" with a Cyrillic а) gets its ASCII form beside it.
        if (scheme != QLatin1String("mailto")) {
            QString site = md::withVisibleControls(target.host(QUrl::FullyDecoded));
            if (const QString ascii = target.host(QUrl::FullyEncoded);
                !ascii.isEmpty() && ascii != target.host(QUrl::FullyDecoded))
                site += QStringLiteral(" (%1)").arg(ascii);
            box.setText(box.text() + u"\n\n" + tr("Site: %1").arg(site));
        }
        // The address as written (Copy takes all of it): plain text without
        // links, or markup in it would load pictures and links in it open.
        // Short enough to read at a glance; all of it when pointed at.
        const QString shown = md::withVisibleControls(url);
        box.setInformativeText(wrappable(elideMiddle(shown, linkPromptLength)));
        makePlainText(box);
        if (shown.size() > linkPromptLength) {
            if (auto *label = box.findChild<QLabel *>(QStringLiteral("qt_msgbox_informativelabel")))
            {
                // In lines: the tooltip keeps text as written, on one line.
                QString lines;
                for (qsizetype at = 0; at < shown.size() && at < 2000; at += 80)
                    lines += (at ? QStringLiteral("\n") : QString()) + shown.mid(at, 80);
                // (A tooltip has no scroll bar: what is past 25 lines is
                // marked as left out. Copy takes all of it.)
                if (shown.size() > 2000)
                    lines += QStringLiteral("\n") + QChar(0x2026);
                label->setToolTip(plainToolTip(lines, 2100));
            }
        }
        QPushButton *open = box.addButton(tr("Open"), QMessageBox::AcceptRole);
        QPushButton *copy = box.addButton(tr("Copy"), QMessageBox::ActionRole);
        // Enter does not leave the app: opening is a deliberate click.
        box.setDefaultButton(box.addButton(QMessageBox::Cancel));
        box.exec();
        if (box.clickedButton() == open)
            openUrl(target);
        else if (box.clickedButton() == copy)
            QGuiApplication::clipboard()->setText(url);
        return;
    }
    // Any other scheme hands the link to whatever program registered it
    // (ms-msdt:, search-ms:, shell:, vscode:, ...). One letter is a Windows
    // drive ("C:/x"): a local path.
    if (scheme.size() > 1 && scheme != QLatin1String("file")) {
        if (confirmLaunch(url))
            openUrl(target);
        return;
    }

    // Local files, relative to the document.
    QString path = scheme == QLatin1String("file") ? target.toLocalFile()
                                                   : QUrl::fromPercentEncoding(url.section(u'#', 0, 0).toUtf8());
    const QString fragment = url.contains(u'#') ? url.section(u'#', 1) : QString();
    if (md::isNetworkPath(path)) // Not even a look: on Windows that is an SMB login.
        return;
    if (QFileInfo(path).isRelative())
        path = tab->file()->linkedFile(path);
    // Checked and opened by the name of the file the OS opens: "evil.exe/."
    // and "evil.exe/x/.." are evil.exe.
    path = md::resolvedLocalPath(path);
    // On Windows QFileInfo looks through a shortcut (.lnk): one whose target
    // is missing, or that cannot be read, "does not exist". The shortcut
    // does; it goes to the OS (after the prompt), which reports it broken.
    if (const QFileInfo info(path); !info.exists() && !info.isShortcut()) {
        plainWarning(this, productName(), tr("The file %1 does not exist.").arg(QDir::toNativeSeparators(path)));
        return;
    }
    const QMimeType mime = QMimeDatabase().mimeTypeForFile(path);
    if (!mime.inherits(QStringLiteral("text/plain"))) {
        // Text (scripts included) opens here; the rest goes to the OS, which
        // runs programs, installers and shortcuts. Only what is known to be
        // passive goes without asking: a folder, a picture, a PDF. Anything
        // else may be a type some program runs (.pyz, .ppsm, .xlsb, .mht ...);
        // a list of the dangerous ones is never complete.
        const QFileInfo info(path);
        const QString shown = QDir::toNativeSeparators(info.absoluteFilePath());
        const bool passive = !md::isLaunchable(path)
                             && (info.isDir()
                                 || (mime.name().startsWith(QLatin1String("image/"))
                                     && mime.name() != QLatin1String("image/svg+xml"))
                                 || mime.name() == QLatin1String("application/pdf"));
        if (!passive
            && !confirmLaunch(shown, info.fileName(),
                              md::isLaunchable(path) ? LaunchKind::Program : LaunchKind::OtherApp))
            return;
        openUrl(QUrl::fromLocalFile(path));
        return;
    }
    if (const auto &pack = tab->file()->pack(); pack && path.startsWith(pack->bundle() + u'/')) {
        // It is there only while the pack is open: changes to it would be lost.
        QMessageBox box(QMessageBox::Information, productName(),
                        tr("%1 is a text inside this pack, and cannot be opened from there. Save the pack as a "
                           "Markdown document (File > Save As), and open the file in the folder assets beside it.")
                            .arg(QFileInfo(path).fileName()),
                        QMessageBox::Ok, this);
        makePlainText(box);
        box.exec();
        return;
    }
    openFile(path, [this, fragment](DocumentTab *opened) {
        if (!fragment.isEmpty())
            openLink(opened, u'#' + fragment);
    });
}

void MainWindow::updateTableActions()
{
    DocumentTab *tab = currentTab();
    TextView *editor = tab && tab->isMarkdown() ? tab->editor() : nullptr;
    const md::TableInfo info = editor ? editor->tableAtCaret() : md::TableInfo();
    const bool editable = editor && !editor->isReadOnly();
    const bool in = editable && info.found;
    const auto enable = [this](const char *id, bool on) { action(QLatin1String(id))->setEnabled(on); };
    enable("table.insert", editable);
    m_insertTableMenu->setEnabled(editable);
    using Op = md::TableOp;
    const std::pair<const char *, Op> ops[] = {
        {"table.rowAbove", Op::RowAbove}, {"table.rowBelow", Op::RowBelow},
        {"table.columnLeft", Op::ColumnLeft}, {"table.columnRight", Op::ColumnRight},
        {"table.deleteRow", Op::DeleteRow}, {"table.deleteColumn", Op::DeleteColumn},
        {"table.deleteTable", Op::DeleteTable}, {"table.moveRowUp", Op::MoveRowUp},
        {"table.moveRowDown", Op::MoveRowDown}, {"table.moveColumnLeft", Op::MoveColumnLeft},
        {"table.moveColumnRight", Op::MoveColumnRight}, {"table.sortAscending", Op::SortAscending},
        {"table.sortDescending", Op::SortDescending}, {"table.transpose", Op::Transpose},
        {"table.realign", Op::Realign}, {"table.toHtml", Op::ToHtml},
        {"table.toPipe", Op::ToPipe}};
    for (const auto &[id, op] : ops)
        enable(id, editable && md::tableOpAvailable(info, op));
    const struct
    {
        const char *id;
        md::TableAlignment alignment;
        Op op;
    } alignments[] = {{"table.alignNone", md::TableAlignment::None, Op::AlignNone},
                      {"table.alignLeft", md::TableAlignment::Left, Op::AlignLeft},
                      {"table.alignCenter", md::TableAlignment::Center, Op::AlignCenter},
                      {"table.alignRight", md::TableAlignment::Right, Op::AlignRight}};
    for (const auto &[id, alignment, op] : alignments) {
        QAction *a = action(QLatin1String(id));
        a->setEnabled(editable && md::tableOpAvailable(info, op));
        a->setCheckable(true);
        a->setChecked(in && info.alignment == alignment);
    }
}

void MainWindow::print(DocumentTab *tab)
{
    tab->file()->takeCellText(); // (The box ends only as the window opens.)
    print::PrintDocument document;
    document.text = tab->text();
    document.info.name = tab->displayName();
    document.info.path = tab->path();
    document.info.date = QDate::currentDate();
    const TextView::CaretRange caret = tab->editor()->primaryCaret();
    document.caretPosition = caret.position;
    document.selectionStart = caret.start();
    document.selectionEnd = caret.end();
    document.tabSize = tab->indentation().tabSize;
    document.markdown = tab->isMarkdown();
    // As the Visual view shows them (VisualView::remoteImagesAllowed).
    document.rareImages = document.markdown && tab->file()->markdownModel()->rareImagesAllowed();
    document.remoteImages = document.markdown && Settings::instance().text(key::remoteImages) != QLatin1String("never")
                            && tab->file()->markdownModel()->remoteConsent() == MarkdownModel::RemoteConsent::Allow;
    // Pictures as the user sized them in the Visual view.
    if (document.markdown && tab->visualView())
        document.figureScales = tab->visualView()->figureScales();
    document.textDocument = tab->document();
    document.baseDirectory = tab->file()->contentFolder();
    document.baseHolder = tab->file()->pack();
    if (tab->file()->pack())
        document.layoutFolder = [file = tab->sharedFile()] { return file->layoutFolder(); };
    document.readOnly = tab->isReadOnly(); // View Only: a caption is for printing only
    // A diagram file prints as its diagram, as the Visual view shows it.
    document.diagram = tab->file()->diagram();
    if (document.diagram != folding::DiagramLanguage::None) {
        document.markdown = true;
        if (tab->visualView())
            document.figureScales = tab->visualView()->figureScales();
    }
    auto *dialog = new print::PrintDialog(document, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    // Printed all the same: said once for a document, and quietly.
    connect(dialog, &print::PrintDialog::printNotKept, this,
            [this, path = document.info.path, name = document.info.name](const QString &reason) {
                if (m_printsNotKept.contains(path))
                    return;
                m_printsNotKept.insert(path);
                statusBar()->showMessage(
                    tr("%1 was printed, but the print could not be added to “Printed before”. %2").arg(name, reason), 8000);
            });
    dialog->open();
}

void MainWindow::insertTable()
{
    DocumentTab *tab = currentTab();
    if (!tab || !tab->isMarkdown() || tab->editor()->isReadOnly())
        return;
    int rows = 3;
    int columns = 3;
    if (askTableSize(this, &rows, &columns))
        tab->editor()->insertTable(rows, columns);
}

void MainWindow::updateModeControls()
{
    // The mode actions, and so the status bar's mode buttons, follow the
    // active tab.
    DocumentTab *tab = currentTab();
    const bool markdown = tab && tab->isMarkdown();
    action(QStringLiteral("file.print"))->setEnabled(tab != nullptr);
    action(QStringLiteral("file.pack"))->setEnabled(markdown);
    // What only a document can do (an item tab, or no tab, is current).
    for (const char *id : {"file.save", "file.saveAs", "edit.find", "edit.replace", "edit.findNext", "edit.findPrevious",
                           "edit.findNextSelection", "edit.findPreviousSelection", "edit.goToLine", "edit.changeLanguage"})
        action(QLatin1String(id))->setEnabled(tab != nullptr);
    action(QStringLiteral("edit.format"))->setEnabled(markdown);
    for (auto it = m_actions.cbegin(); it != m_actions.cend(); ++it) {
        if (it.key().startsWith(QLatin1String("format.")))
            it.value()->setEnabled(markdown);
    }
    for (auto it = m_actions.cbegin(); it != m_actions.cend(); ++it) {
        if (it.key().startsWith(QLatin1String("table.")))
            it.value()->setEnabled(markdown);
    }
    const bool modes = tab && tab->hasVisualView();
    for (QAction *action : m_modeGroup->actions())
        action->setEnabled(modes);
    const bool rendered = modes && tab->viewMode() != DocumentTab::ViewMode::Source;
    action(QStringLiteral("view.collapseAll"))->setEnabled(rendered);
    action(QStringLiteral("view.expandAll"))->setEnabled(rendered);
    m_layoutMenu->menuAction()->setEnabled(tab && tab->canUseLayouts());
    if (!modes) {
        // An exclusive group cannot be fully unchecked; drop exclusivity briefly.
        m_modeGroup->setExclusionPolicy(QActionGroup::ExclusionPolicy::None);
        for (QAction *action : m_modeGroup->actions())
            action->setChecked(false);
        m_modeGroup->setExclusionPolicy(QActionGroup::ExclusionPolicy::Exclusive);
        return;
    }
    modeAction(tab)->setChecked(true);
}

} // namespace vn
