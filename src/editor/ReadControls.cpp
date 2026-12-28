#include "ReadControls.h"

#include "../Theme.h"

#include <QPainter>
#include <QPainterPath>
#include <QTimer>

namespace vn::columns {

Sizing sizing(int viewWidth, qreal charWidth, int textInset, int wanted, int chars)
{
    const int room = qMax(1, viewWidth - 2 * sideRoom);
    const auto textWidth = [charWidth](int n) { return qMax(1, qRound(n * charWidth)); };
    // Standalone views also accept widths below the tab's 50-character minimum.
    const int minimum = qMin(50, chars);
    const int fit = qMax(1, (room + gap) / (textInset + textWidth(minimum) + gap));
    const int fitAtWish = qMax(1, (room + gap) / (textInset + textWidth(chars) + gap));
    const int count = wanted > 0 ? qMin(wanted, fit) : fitAtWish;
    const int available = qMax(1, (room + gap) / count - gap - textInset);
    int maxChars = 100;
    while (maxChars > minimum && textWidth(maxChars) > available)
        maxChars = qMax(minimum, maxChars - 5);
    const int shown = qMin(chars, maxChars);
    // There is always one column, even when it has less room than the minimum.
    return {count, fit, shown, maxChars, qMin(textWidth(shown), available)};
}

int spreadGap(int viewWidth, int count, int columnWidth)
{
    if (count < 2)
        return gap;
    const int spare = qMax(0, viewWidth - count * columnWidth);
    const int even = spare / (count + 1);
    if (even >= sideRoom)
        return qMax(gap, even);
    return qMax(gap, (spare - 2 * sideRoom) / (count - 1));
}

PageButton::PageButton(Direction direction, bool round, QWidget *parent)
    : QAbstractButton(parent)
    , m_direction(direction)
    , m_round(round)
{
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::ArrowCursor);
    setAttribute(Qt::WA_Hover);
    const int size = round ? pageArrowSize : lineButtonSize;
    setFixedSize(size, size);
}

void PageButton::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const bool hot = isEnabled() && underMouse();
    if (m_round) {
        QPainterPath circle;
        circle.addEllipse(r);
        painter.fillPath(circle, theme::color(isDown() ? theme::Role::panelTitle
                                              : hot     ? theme::Role::sideBarHover
                                                        : theme::Role::sideBar));
        painter.setPen(theme::color(theme::Role::divider));
        painter.drawPath(circle);
    } else if (hot) {
        QPainterPath box;
        box.addRoundedRect(r, 3, 3);
        painter.fillPath(box, theme::color(isDown() ? theme::Role::panelTitle : theme::Role::sideBarHover));
    }
    // A chevron 10 px across, as in the mockups' 8-unit glyph.
    const qreal s = 1.25;
    const QPointF c = QRectF(rect()).center();
    QPolygonF chevron;
    switch (m_direction) {
    case Direction::Left:
        chevron << c + QPointF(1.5 * s, -3 * s) << c + QPointF(-1.5 * s, 0) << c + QPointF(1.5 * s, 3 * s);
        break;
    case Direction::Right:
        chevron << c + QPointF(-1.5 * s, -3 * s) << c + QPointF(1.5 * s, 0) << c + QPointF(-1.5 * s, 3 * s);
        break;
    case Direction::Up:
        chevron << c + QPointF(-3 * s, 1.5 * s) << c + QPointF(0, -1.5 * s) << c + QPointF(3 * s, 1.5 * s);
        break;
    case Direction::Down:
        chevron << c + QPointF(-3 * s, -1.5 * s) << c + QPointF(0, 1.5 * s) << c + QPointF(3 * s, -1.5 * s);
        break;
    }
    painter.setPen(QPen(theme::color(isEnabled() ? theme::Role::text : theme::Role::mutedText), 1.5, Qt::SolidLine,
                        Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolyline(chevron);
}

// How long the note stays.
static constexpr int noteTime = 3000;

CaretNote::CaretNote(QWidget *viewport)
    : QLabel(viewport)
    , m_timer(new QTimer(this))
{
    setObjectName(QStringLiteral("ColumnsCaretNote"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    m_timer->setSingleShot(true);
    m_timer->setInterval(noteTime);
    connect(m_timer, &QTimer::timeout, this, &QWidget::hide);
}

void CaretNote::showUnder(int left, int top, bool forward)
{
    setText(forward ? tr("Caret moved to the next column →") : tr("← Caret moved to the previous column"));
    // (Set each time: the theme may have changed since.)
    const QPalette colors = parentWidget()->palette();
    setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 3px;"
                                 " padding: 1px 6px; }")
                      .arg(colors.color(QPalette::ToolTipBase).name(), colors.color(QPalette::ToolTipText).name(),
                           theme::color(theme::Role::divider).name()));
    adjustSize();
    move(left, qMax(0, qMin(top, parentWidget()->height() - height())));
    show();
    raise();
    m_timer->start();
}

} // namespace vn::columns
