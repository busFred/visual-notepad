#include "print/PrintSetCards.h"

#include "Theme.h"

#include <QCoreApplication>
#include <QPainter>
#include <QPainterPath>

namespace vn::print {

namespace {

constexpr int cardWidth = 114;
constexpr int edge = 8;       // Inside a card
constexpr int pagesHigh = 116; // The room of its small pages
constexpr int between = 4;    // Two of them

QString tr(const char *text)
{
    return QCoreApplication::translate("vn::print::PrintDialog", text);
}

} // namespace

PrintSetCard::PrintSetCard(PrintSet set, QWidget *parent)
    : QAbstractButton(parent)
    , m_set(set)
{
    setCheckable(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    switch (set) {
    case PrintSet::LargePictures:
        setObjectName(QStringLiteral("setLargePictures"));
        setText(tr("Large pictures"));
        m_note = tr("Each picture on its own, as large as it can be.");
        break;
    case PrintSet::Balanced:
        setObjectName(QStringLiteral("setBalanced"));
        setText(tr("Balanced"));
        m_note = tr("Side by side while large enough.");
        break;
    case PrintSet::SavePaper:
        setObjectName(QStringLiteral("setSavePaper"));
        setText(tr("Save paper"));
        m_note = tr("Side by side, two columns, narrow margins.");
        break;
    }
    setAccessibleName(text());
    setAccessibleDescription(m_note);
}

void PrintSetCard::setPages(const QList<QImage> &pages, const QString &count)
{
    m_pages = pages;
    m_count = count;
    setAccessibleDescription(count.isEmpty() ? m_note : m_note + u' ' + count);
    update();
}

QSize PrintSetCard::pageRoom(int count)
{
    const int width = cardWidth - 2 * edge;
    if (count <= 1)
        return {width, pagesHigh};
    return {(width - between) / 2, count == 2 ? pagesHigh : (pagesHigh - between) / 2};
}

QSize PrintSetCard::sizeHint() const
{
    // (Four lines of the note: as many as the longest one takes.)
    const int line = fontMetrics().lineSpacing();
    return {cardWidth, edge + line + 6 + pagesHigh + 6 + 4 * line + 4 + line + edge};
}

void PrintSetCard::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const bool chosen = isChecked();
    const qreal line = chosen ? 2 : 1;
    painter.setPen(QPen(theme::color(chosen || hasFocus() ? theme::Role::switchOn : theme::Role::divider), line));
    painter.setBrush(theme::color(underMouse() && !chosen ? theme::Role::buttonHover : theme::Role::editor));
    painter.drawRoundedRect(QRectF(rect()).adjusted(line / 2, line / 2, -line / 2, -line / 2), 3, 3);
    if (hasFocus() && chosen) {
        // (Marked already: the focus as a line inside.)
        painter.setPen(QPen(theme::color(theme::Role::switchOn), 1, Qt::DotLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(rect()).adjusted(4.5, 4.5, -4.5, -4.5), 2, 2);
    }

    QFont bold = font();
    bold.setBold(true);
    const int text = fontMetrics().lineSpacing();
    const QRect inside = rect().adjusted(edge, edge, -edge, -edge);
    painter.setPen(theme::color(theme::Role::text));
    painter.setFont(bold);
    painter.drawText(QRect(inside.left(), inside.top(), inside.width(), text), Qt::AlignLeft | Qt::AlignVCenter,
                     QFontMetrics(bold).elidedText(this->text(), Qt::ElideRight, inside.width()));
    painter.drawText(QRect(inside.left(), inside.bottom() + 1 - text, inside.width(), text), Qt::AlignLeft | Qt::AlignVCenter,
                     m_count);
    painter.setFont(font());
    painter.setPen(theme::color(theme::Role::mutedText));
    const int notes = inside.top() + text + 6 + pagesHigh + 6;
    painter.drawText(QRect(inside.left(), notes, inside.width(), 4 * text), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                     m_note);

    // The small pages, in the middle of their room, white with a thin line.
    const int count = int(qMin<qsizetype>(m_pages.size(), mostPages));
    if (count == 0)
        return;
    const QSize room = pageRoom(count);
    const int inRow = count > 1 ? 2 : 1;
    const int rows = (count + inRow - 1) / inRow;
    const QRect area(inside.left(), inside.top() + text + 6, inside.width(), pagesHigh);
    for (int i = 0; i < count; ++i) {
        const QSizeF size = QSizeF(m_pages.at(i).size()).scaled(room, Qt::KeepAspectRatio);
        const int row = i / inRow;
        const QPointF centre(area.left() + (i % inRow) * (room.width() + between) + room.width() / 2.0,
                             area.top() + (area.height() - rows * room.height() - (rows - 1) * between) / 2.0
                                 + row * (room.height() + between) + room.height() / 2.0);
        const QRectF page = QRectF(centre - QPointF(size.width(), size.height()) / 2, size).toAlignedRect();
        painter.drawImage(page, m_pages.at(i));
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(theme::color(theme::Role::divider));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(page.adjusted(0, 0, -1, -1));
        painter.setRenderHint(QPainter::Antialiasing);
    }
}

} // namespace vn::print
