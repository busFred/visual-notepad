#include "ItemTab.h"

#include "DocumentTab.h"
#include "markdown/BlockRenderer.h"
#include "markdown/BlockViewer.h"
#include "markdown/ImageViewer.h"
#include "markdown/MarkdownModel.h"
#include "markdown/MathRenderer.h"
#include "markdown/RemoteImages.h"
#include "markdown/ZoomBar.h"

#include <QAbstractScrollArea>
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMetaMethod>
#include <QTextBlock>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>

namespace vn {

namespace {

QList<ItemTab *> &registry()
{
    static QList<ItemTab *> items;
    return items;
}

} // namespace

ItemTab::ItemTab(DocumentTab *document, const ItemRequest &request, QDialog *viewer)
    : m_document(document)
    , m_request(request)
    , m_viewer(viewer)
{
    registry().append(this);
    // The make() that made the viewer is not needed again (and may hold a
    // render).
    m_request.make = nullptr;

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    // The note looks like the visual view's bar about remote pictures.
    m_note = new QFrame(this);
    m_note->setObjectName(QStringLiteral("ItemNote"));
    m_note->setAttribute(Qt::WA_StyledBackground);
    auto *noteLayout = new QHBoxLayout(m_note);
    noteLayout->setContentsMargins(12, 6, 12, 6);
    auto *noteText = new QLabel(tr("No longer in the document. This is how it last looked."), m_note);
    noteText->setWordWrap(true);
    noteLayout->addWidget(noteText, 1);
    m_note->hide();
    layout->addWidget(m_note);

    m_preferredSize = viewer->size();
    // The viewer as a part of this tab, not a window: no title bar, and
    // Escape no longer closes it (see the viewers' keyPressEvent).
    viewer->setParent(this, Qt::Widget);
    // Made as a window that deletes itself when closed; this tab owns it now
    // (a close, say from the window system, must not leave it dangling).
    viewer->setAttribute(Qt::WA_DeleteOnClose, false);
    viewer->setMinimumSize(0, 0);
    layout->addWidget(viewer, 1);
    if (auto *canvas = viewer->findChild<QAbstractScrollArea *>())
        viewer->setFocusProxy(canvas);
    else
        viewer->setFocusPolicy(Qt::StrongFocus); // The picture viewer takes the zoom keys itself.
    setFocusProxy(viewer);
    viewer->show();
    connect(viewer, &QWidget::windowTitleChanged, this, &ItemTab::titleChanged);

    if (document) {
        setLines(request.firstLine, request.lastLine);
        connect(document, &DocumentTab::titleChanged, this, &ItemTab::titleChanged);
        // Deferred: the document may be going with the window that holds
        // this tab too, which then takes this tab along.
        connect(document, &QObject::destroyed, this, [this] { QTimer::singleShot(0, this, &ItemTab::documentGone); });
        if (MarkdownModel *model = document->file()->markdownModel()) {
            connect(model, &MarkdownModel::reparsed, this, &ItemTab::refresh);
            // Shown while the document is in Source (which parses nothing),
            // edits are parsed for this tab.
            connect(model, &MarkdownModel::reparseDue, this, [this, model] {
                if (isVisible())
                    model->flushInBackground();
            });
            // The document's language changed: its rendered view went, or
            // shows another kind of document. Nothing tells this tab of its
            // item any more. (Shown there again, the item opens anew.)
            const auto lost = [this] {
                m_request.refresh = nullptr;
                m_waiting = false;
                m_wanted.reset();
                setOrphaned(true);
            };
            connect(model, &QObject::destroyed, this, lost);
            connect(model, &MarkdownModel::diagramChanged, this, lost);
        }
    }
    // What it waits for (ItemRefresh::Pending) is in.
    const auto arrived = [this] {
        if (m_waiting)
            refresh();
    };
    connect(&DiagramNotifier::instance(), &DiagramNotifier::ready, this, arrived);
    connect(&math::Notifier::instance(), &math::Notifier::ready, this, arrived);
    connect(&RemoteImages::instance(), &RemoteImages::ready, this, arrived);
    connect(this, &ItemTab::titleChanged, this, [this] {
        if (isWindow())
            setWindowTitle(title());
    });
}

ItemTab::~ItemTab()
{
    registry().removeAll(this);
}

QList<ItemTab *> ItemTab::all()
{
    return registry();
}

ItemTab *ItemTab::find(const DocumentTab *document, const ItemRequest &request)
{
    // (One whose block is gone is no longer that item.)
    const auto ofItem = [&](const ItemTab *item) {
        return item->m_document == document && !item->m_orphaned && item->m_request.kind == request.kind
               && item->m_request.set == request.set;
    };
    const auto isIt = [&](const ItemTab *item) {
        return item->m_request.picture == request.picture && item->lines().first == request.firstLine;
    };
    for (ItemTab *item : std::as_const(registry())) {
        if (ofItem(item) && isIt(item))
            return item;
    }
    // Behind another tab nothing is looked at after an edit, so a picture
    // whose address changed there still has its old one. Such a tab looks now
    // (it is about to be shown anyway) before it is told it is another item.
    for (ItemTab *item : std::as_const(registry())) {
        if (ofItem(item) && item->m_stale) {
            item->look();
            if (ofItem(item) && isIt(item))
                return item;
        }
    }
    return nullptr;
}

QString ItemTab::title() const
{
    const QString name = m_document ? m_document->displayName() : QString();
    switch (m_request.kind) {
    case ItemRequest::Kind::Diagram:
        return tr("Diagram – %1").arg(name);
    case ItemRequest::Kind::Table:
        return tr("Table – %1").arg(name);
    case ItemRequest::Kind::Equation:
        return tr("Equation – %1").arg(name);
    case ItemRequest::Kind::Figure:
        break;
    }
    return tr("Figure – %1").arg(name);
}

QString ItemTab::description() const
{
    return m_viewer ? m_viewer->windowTitle() : QString();
}

std::pair<int, int> ItemTab::lines() const
{
    if (m_start.isNull())
        return {-1, -1};
    return {m_start.blockNumber(), qMax(m_start.blockNumber(), m_end.blockNumber())};
}

QString ItemTab::source() const
{
    if (m_start.isNull() || m_end.position() <= m_start.position())
        return {};
    QTextCursor range(m_start);
    range.setPosition(m_end.position(), QTextCursor::KeepAnchor);
    return range.selectedText();
}

QImage ItemTab::image() const
{
    if (auto *pictures = qobject_cast<ImageViewer *>(m_viewer))
        return pictures->image();
    if (auto *block = qobject_cast<BlockViewer *>(m_viewer))
        return block->image();
    return {};
}

void ItemTab::showPicture(int index)
{
    if (auto *pictures = qobject_cast<ImageViewer *>(m_viewer))
        pictures->showPicture(index);
}

void ItemTab::zoom(int steps)
{
    ZoomBar *bar = m_viewer ? m_viewer->findChild<ZoomBar *>() : nullptr;
    if (!bar)
        return;
    if (steps == 0)
        Q_EMIT bar->fitRequested();
    for (int i = 0; i < steps; ++i)
        Q_EMIT bar->zoomInRequested();
    for (int i = 0; i > steps; --i)
        Q_EMIT bar->zoomOutRequested();
}

void ItemTab::makeWindow(const QPoint &globalPos, const QSize &size)
{
    // No parent: an ordinary window, not one kept in front of the main window.
    setParent(nullptr);
    useOrdinaryWindow(this);
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(title());
    resize(size.expandedTo(QSize(320, 240)));
    move(globalPos);
    show();
    raise();
    activateWindow();
}

void ItemTab::setLines(int first, int last)
{
    if (!m_document)
        return;
    QTextDocument *doc = m_document->document();
    const QTextBlock firstBlock = doc->findBlockByNumber(qBound(0, first, doc->blockCount() - 1));
    const QTextBlock lastBlock = doc->findBlockByNumber(qBound(0, last, doc->blockCount() - 1));
    m_start = QTextCursor(firstBlock);
    m_start.setKeepPositionOnInsert(true);
    m_end = QTextCursor(doc);
    m_end.setPosition(lastBlock.position() + lastBlock.length() - 1);
    m_source = source();
}

void ItemTab::refresh()
{
    if (!m_document || !m_viewer || m_start.isNull() || !m_request.refresh)
        return;
    // Behind another tab nothing is drawn for it: it looks again when shown
    // (showEvent). Its lines follow the edits meanwhile.
    if (!isVisible()) {
        m_stale = true;
        return;
    }
    look();
}

void ItemTab::look()
{
    m_stale = false;
    const QString now = source();
    if (now == m_source && !m_waiting)
        return;
    m_source = now;
    m_waiting = false;
    // Its whole text was deleted: what it waited for is not wanted.
    if (m_end.position() <= m_start.position()) {
        m_wanted.reset();
        setOrphaned(true);
        return;
    }
    const auto [first, last] = lines();
    const ItemRefresh shown = m_request.refresh(m_viewer, m_request.picture, first, last);
    m_wanted = shown.wanted;
    if (shown.status == ItemRefresh::Status::Pending) {
        // Drawn on a worker: the viewer keeps the last picture until then.
        m_waiting = true;
        return;
    }
    setOrphaned(shown.status == ItemRefresh::Status::Gone);
    if (shown.status == ItemRefresh::Status::Shown) {
        setLines(shown.firstLine, shown.lastLine);
        m_request.picture = shown.picture;
    }
}

void ItemTab::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_stale)
        refresh();
}

void ItemTab::setOrphaned(bool orphaned)
{
    if (m_orphaned == orphaned)
        return;
    m_orphaned = orphaned;
    m_note->setVisible(orphaned);
}

void ItemTab::documentGone()
{
    if (isWindow()) {
        close();
        return;
    }
    if (isSignalConnected(QMetaMethod::fromSignal(&ItemTab::closeRequested)))
        Q_EMIT closeRequested();
    else
        deleteLater();
}

void ItemTab::keyPressEvent(QKeyEvent *event)
{
    // As the viewers' windows did, Escape closes a window of its own.
    if (isWindow() && event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        close();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace vn
