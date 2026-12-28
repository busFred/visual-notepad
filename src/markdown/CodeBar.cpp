#include "CodeBar.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QToolButton>

namespace vn {

namespace {
constexpr int copiedShownMs = 1500;
}

CodeBar::CodeBar(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("CodeBar"));
    setAttribute(Qt::WA_StyledBackground);
    setFocusPolicy(Qt::NoFocus);
    // A child of the viewport, which has the text cursor.
    setCursor(Qt::ArrowCursor);
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(1, 1, 1, 1);
    m_button = new QToolButton(this);
    m_button->setObjectName(QStringLiteral("TableToolButton")); // The table toolbar's look.
    m_button->setToolTip(tr("Copy the whole code"));
    m_button->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(m_button);
    connect(m_button, &QToolButton::clicked, this, &CodeBar::copyRequested);
    m_copied.setSingleShot(true);
    m_copied.setInterval(copiedShownMs);
    connect(&m_copied, &QTimer::timeout, this, [this] { showCopied(false); });
    showCopied(false);
    sizeButton();
}

void CodeBar::showCopied(bool done)
{
    m_button->setText(done ? tr("Copied") : tr("Copy"));
    if (done)
        m_copied.start();
    else
        m_copied.stop();
}

void CodeBar::sizeButton()
{
    // As wide as the wider of its texts.
    const QString now = m_button->text();
    m_button->setMinimumWidth(0);
    int width = 0;
    for (const QString &text : {tr("Copy"), tr("Copied")}) {
        m_button->setText(text);
        width = qMax(width, m_button->sizeHint().width());
    }
    m_button->setText(now);
    m_button->setMinimumWidth(width);
    adjustSize();
}

void CodeBar::changeEvent(QEvent *event)
{
    QFrame::changeEvent(event);
    if (m_button && (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange))
        sizeButton();
}

void CodeBar::leaveEvent(QEvent *event)
{
    QFrame::leaveEvent(event);
    Q_EMIT pointerLeft();
}

void CodeBar::mousePressEvent(QMouseEvent *event)
{
    event->accept();
}

void CodeBar::mouseReleaseEvent(QMouseEvent *event)
{
    event->accept();
}

void CodeBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    event->accept();
}

} // namespace vn
