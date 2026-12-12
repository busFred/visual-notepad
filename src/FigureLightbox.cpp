#include "FigureLightbox.h"

#include "DocumentTab.h"
#include "ItemTab.h"
#include "PlainText.h"

#include <QApplication>
#include <QDialog>
#include <QFrame>
#include <QGuiApplication>
#include <QStyleHints>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace vn {

namespace {

// Room left around the card at the window's edges, and the least it shrinks
// to (on a window bigger than that).
constexpr int edgeRoom = 32;
const QSize leastCard(520, 340);
// Buttons a finger can hit, as tall as a tab.
constexpr int buttonHeight = 32;

} // namespace

FigureLightbox::FigureLightbox(ItemTab *item, QWidget *window)
    : QWidget(window)
    , m_item(item)
{
    setObjectName(QStringLiteral("FigureLightbox"));
    setFocusPolicy(Qt::NoFocus);
    if (QWidget *focus = QApplication::focusWidget(); focus && window->isAncestorOf(focus))
        m_returnFocus = focus;
    m_wanted = item->preferredSize();

    m_card = new QFrame(this);
    m_card->setObjectName(QStringLiteral("LightboxCard"));
    m_card->setAttribute(Qt::WA_StyledBackground);
    auto *layout = new QVBoxLayout(m_card);
    // (Its style sheet's border is inside it already.)
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QWidget(m_card);
    header->setObjectName(QStringLiteral("LightboxHeader"));
    header->setAttribute(Qt::WA_StyledBackground);
    auto *row = new QHBoxLayout(header);
    row->setContentsMargins(14, 6, 6, 6);
    row->setSpacing(8);
    m_title = new QLabel(header);
    m_title->setObjectName(QStringLiteral("LightboxTitle"));
    // The document's text (a heading, a file name): shown as written, never
    // read as markup (an <img> in it would load the picture it names).
    m_title->setTextFormat(Qt::PlainText);
    m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_title->installEventFilter(this);
    row->addWidget(m_title, 1);
    const auto button = [header, row](const QString &text, const QString &name, const QString &tip) {
        auto *b = new QPushButton(text, header);
        b->setObjectName(name);
        b->setProperty("lightboxButton", true);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::StrongFocus);
        b->setAutoDefault(false);
        b->setMinimumHeight(buttonHeight);
        row->addWidget(b);
        return b;
    };
    // Alt+T and Alt+N, where Qt makes keys of "&" (not on macOS, which has
    // no such keys and where Option+letter types a character; Command+N is
    // New File): there Tab reaches them and Space presses them.
    m_toTab = button(tr("Open as &Tab"), QStringLiteral("LightboxToTab"), tr("Open it in a tab beside the document"));
    m_toWindow = button(tr("Open in &New Window"), QStringLiteral("LightboxToWindow"),
                        tr("Open it in a window of its own"));
    m_close = new QToolButton(header);
    m_close->setObjectName(QStringLiteral("LightboxClose"));
    m_close->setText(QStringLiteral("×"));
    m_close->setToolTip(tr("Close (Esc)"));
    m_close->setAccessibleName(tr("Close"));
    m_close->setCursor(Qt::PointingHandCursor);
    m_close->setFocusPolicy(Qt::StrongFocus);
    m_close->setFixedSize(buttonHeight, buttonHeight);
    row->addWidget(m_close);
    layout->addWidget(header);

    item->setParent(m_card);
    layout->addWidget(item, 1);
    item->show();

    connect(m_toTab, &QAbstractButton::clicked, this, &FigureLightbox::openAsTabRequested);
    connect(m_toWindow, &QAbstractButton::clicked, this, &FigureLightbox::openInWindowRequested);
    connect(m_close, &QAbstractButton::clicked, this, &FigureLightbox::dismiss);
    connect(item, &ItemTab::titleChanged, this, &FigureLightbox::updateTitle);
    // The document is gone (ItemTab::documentGone), or the item was closed
    // from outside.
    connect(item, &ItemTab::closeRequested, this, &FigureLightbox::dismiss);
    connect(item, &QObject::destroyed, this, &FigureLightbox::dismiss);

    m_shown.start();
    window->installEventFilter(this);
    setGeometry(window->rect());
    raise();
    show();
    place();
    updateTitle();
    item->setFocus(Qt::OtherFocusReason);
}

FigureLightbox::~FigureLightbox()
{
    // The item still in it goes with it: not a reason to close again.
    if (m_item)
        m_item->disconnect(this);
}

FigureLightbox *FigureLightbox::of(const ItemTab *item)
{
    for (QWidget *up = item ? item->parentWidget() : nullptr; up; up = up->parentWidget()) {
        if (auto *box = qobject_cast<FigureLightbox *>(up))
            return box;
        if (up->isWindow())
            break;
    }
    return nullptr;
}

ItemTab *FigureLightbox::takeItem()
{
    ItemTab *item = m_item;
    if (!item)
        return nullptr;
    item->disconnect(this);
    m_item = nullptr;
    item->hide();
    item->setParent(nullptr);
    dismiss();
    return item;
}

void FigureLightbox::dismiss()
{
    if (m_closing)
        return;
    m_closing = true;
    if (QWidget *window = parentWidget())
        window->removeEventFilter(this);
    hide();
    if (m_returnFocus && m_returnFocus->isVisible())
        m_returnFocus->setFocus(Qt::OtherFocusReason);
    Q_EMIT closed();
    deleteLater();
}

void FigureLightbox::place()
{
    const QRect area = rect().adjusted(edgeRoom, edgeRoom, -edgeRoom, -edgeRoom);
    auto *header = m_title->parentWidget();
    // Room for the buttons and some of the title.
    const int least = qMax(leastCard.width(), header->minimumSizeHint().width() + 160);
    QSize size = (m_wanted + QSize(2, header->sizeHint().height() + 2)).expandedTo(QSize(least, leastCard.height()));
    size = size.boundedTo(area.size()).expandedTo(QSize(1, 1));
    QRect card(QPoint(0, 0), size);
    card.moveCenter(rect().center());
    m_card->setGeometry(card);
}

void FigureLightbox::updateTitle()
{
    QString text = m_item ? m_item->description() : QString();
    if (text.isEmpty() && m_item)
        text = m_item->title();
    m_title->setToolTip(plainToolTip(text, 4096));
    // For a screen reader: what its tab would be called, and what the viewer
    // calls it.
    m_card->setAccessibleName(m_item ? m_item->title() : QString());
    m_card->setAccessibleDescription(m_item ? m_item->description() : QString());
    m_title->setText(m_title->fontMetrics().elidedText(text, Qt::ElideRight, qMax(0, m_title->width())));
}

bool FigureLightbox::event(QEvent *event)
{
    // Escape is the lightbox's, whatever a shortcut of the window says.
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

bool FigureLightbox::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Resize) {
        if (watched == parentWidget()) {
            setGeometry(parentWidget()->rect());
            place();
        } else if (watched == m_title) {
            updateTitle();
        }
    }
    return QWidget::eventFilter(watched, event);
}

void FigureLightbox::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), QColor(0, 0, 0, 140));
    // A soft shadow under the card.
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    for (int i = 1; i <= 6; ++i) {
        QPainterPath path;
        path.addRoundedRect(QRectF(m_card->geometry()).adjusted(-i, -i + 2, i, i + 2), 6 + i, 6 + i);
        painter.fillPath(path, QColor(0, 0, 0, 18));
    }
}

void FigureLightbox::mousePressEvent(QMouseEvent *event)
{
    m_pressAt = event->position().toPoint();
    // A press as soon as it opened is the second click of a double-click on
    // the figure (the first opened it): not one to close it.
    m_pressCloses = m_shown.elapsed() >= QGuiApplication::styleHints()->mouseDoubleClickInterval();
    event->accept();
}

void FigureLightbox::mouseDoubleClickEvent(QMouseEvent *event)
{
    // (Not another press, as QWidget's own takes it.)
    event->accept();
}

void FigureLightbox::mouseReleaseEvent(QMouseEvent *event)
{
    // Pressed and let go outside the card: closed (on the release, so that
    // nothing under it gets one).
    event->accept();
    if (event->button() == Qt::LeftButton && m_pressCloses && !m_card->geometry().contains(event->position().toPoint())
        && !m_card->geometry().contains(m_pressAt))
        dismiss();
}

void FigureLightbox::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        dismiss();
        return;
    }
    QWidget::keyPressEvent(event);
}

bool FigureLightbox::focusNextPrevChild(bool next)
{
    // Tab goes round the lightbox's own controls, not on to the window under
    // it.
    QWidget *start = QApplication::focusWidget();
    if (!start || !isAncestorOf(start))
        start = m_close;
    QWidget *w = start;
    for (int guard = 0; guard < 10000; ++guard) {
        w = next ? w->nextInFocusChain() : w->previousInFocusChain();
        if (!w || w == start)
            break;
        if (isAncestorOf(w) && !w->focusProxy() && w->isVisible() && w->isEnabled()
            && (w->focusPolicy() & Qt::TabFocus)) {
            w->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
            return true;
        }
    }
    return true;
}

} // namespace vn
