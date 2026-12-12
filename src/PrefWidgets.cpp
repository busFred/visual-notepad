#include "PrefWidgets.h"

#include "Theme.h"
#include "TouchScrollArea.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QStyle>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>

namespace vn::pref {

Switch::Switch(QWidget *parent)
    : QAbstractButton(parent)
{
    setCheckable(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(40, 22);
}

void Switch::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(isChecked() ? theme::color(theme::Role::switchOn) : theme::color(theme::Role::divider));
    p.drawRoundedRect(QRectF(0, 0, 40, 22), 11, 11);

    const qreal x = isChecked() ? 20 : 2;
    p.setBrush(QColor(0, 0, 0, 50));
    p.drawEllipse(QRectF(x, 3, 18, 18));
    p.setBrush(Qt::white);
    p.drawEllipse(QRectF(x, 2, 18, 18));

    if (hasFocus()) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(theme::color(theme::Role::accent), 1));
        p.drawRoundedRect(QRectF(0.5, 0.5, 39, 21), 10.5, 10.5);
    }
}

void repolish(QWidget *w)
{
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

void assignMnemonics(QWidget *page, QSet<QChar> used)
{
    for (QLabel *label : page->findChildren<QLabel *>()) {
        const QString text = label->text();
        if (!label->buddy() || text.contains(QLatin1Char('&')) || Qt::mightBeRichText(text))
            continue;
        const auto usable = [&](int i) {
            const QChar c = text[i].toLower();
            return c.isLetterOrNumber() && c.unicode() < 128 && !used.contains(c);
        };
        int at = -1;
        for (int i = 0; i < text.size() && at < 0; ++i) {
            if ((i == 0 || text[i - 1].isSpace()) && usable(i))
                at = i;
        }
        for (int i = 0; i < text.size() && at < 0; ++i) {
            if (usable(i))
                at = i;
        }
        if (at < 0)
            continue;
        used.insert(text[at].toLower());
        label->setText(QString(text).insert(at, QLatin1Char('&')));
    }
}

QLabel *heading(const QString &text)
{
    auto *label = new QLabel(text);
    label->setObjectName(QStringLiteral("PrefHeading"));
    return label;
}

QWidget *row(const QString &label, QWidget *control)
{
    auto *row = new QWidget;
    row->setObjectName(QStringLiteral("PrefRow"));
    row->setMinimumHeight(30);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(rowIndent, 0, 0, 0);
    layout->setSpacing(12);
    auto *text = new QLabel(label);
    text->setWordWrap(true);
    layout->addWidget(text, 1);
    if (control) {
        layout->addWidget(control, 0, Qt::AlignRight | Qt::AlignVCenter);
        text->setBuddy(control);
    }
    return row;
}

QToolButton *addInfo(QWidget *row, const QString &text)
{
    auto *layout = qobject_cast<QHBoxLayout *>(row->layout());
    layout->setStretch(0, 0);
    // No longer stretched, the label would wrap at its own guess of a width:
    // room for a line of it (as much as a short label has).
    if (auto *text = qobject_cast<QLabel *>(layout->itemAt(0)->widget()))
        text->setMinimumWidth(qMin(text->fontMetrics().horizontalAdvance(text->text()) + 2, 260));
    auto *info = new QToolButton(row);
    info->setObjectName(QStringLiteral("PrefInfo"));
    info->setText(QStringLiteral("ⓘ"));
    info->setAccessibleName(QObject::tr("More information"));
    info->setAutoRaise(true);
    layout->insertWidget(1, info);
    layout->insertStretch(2, 1);
    QObject::connect(info, &QToolButton::clicked, info, [info, text] {
        auto *popup = new QFrame(info->window(), Qt::Popup);
        popup->setObjectName(QStringLiteral("PrefInfoPopup"));
        popup->setAttribute(Qt::WA_DeleteOnClose);
        // A click on the ⓘ that closes it doesn't open it again.
        popup->setAttribute(Qt::WA_NoMouseReplay);
        auto *box = new QVBoxLayout(popup);
        auto *message = new QLabel(text, popup);
        message->setWordWrap(true);
        message->setMaximumWidth(300);
        box->addWidget(message);
        popup->adjustSize();
        const QRect screen = info->screen()->availableGeometry();
        QPoint at = info->mapToGlobal(QPoint(0, info->height()));
        at.setX(qBound(screen.left(), at.x(), qMax(screen.left(), screen.right() - popup->width() + 1)));
        at.setY(qBound(screen.top(), at.y(), qMax(screen.top(), screen.bottom() - popup->height() + 1)));
        popup->move(at);
        popup->show();
    });
    return info;
}

QComboBox *comboBox(int minimumWidth)
{
    auto *combo = new QComboBox;
    touch::enableKineticScrolling(combo->view());
    combo->setMinimumWidth(minimumWidth);
    combo->setFixedHeight(26);
    return combo;
}

QToolButton *smallButton(const QString &text, const QString &name, QWidget *parent)
{
    auto *button = new QToolButton(parent);
    button->setObjectName(name);
    button->setText(text);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedSize(26, 26);
    button->setProperty("prefSmall", true);
    return button;
}

QPushButton *textButton(const QString &text, const QString &name, QWidget *parent)
{
    auto *button = new QPushButton(text, parent);
    button->setObjectName(name);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::StrongFocus);
    return button;
}

QToolButton *addResetButton(QWidget *row, const QString &name)
{
    auto *button = smallButton({}, name);
    QSizePolicy policy = button->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    button->setSizePolicy(policy);
    button->hide();
    qobject_cast<QHBoxLayout *>(row->layout())->addWidget(button);
    const auto icon = [button] {
        // At the screen's density, then in the text colour.
        QPixmap pixmap = QIcon(QStringLiteral(":/vn/icons/reset.svg")).pixmap(QSize(16, 16), button->devicePixelRatioF());
        QPainter painter(&pixmap);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(pixmap.rect(), theme::color(theme::Role::text));
        painter.end();
        button->setIcon(QIcon(pixmap));
    };
    icon();
    QObject::connect(&theme::notifier(), &theme::Notifier::changed, button, icon);
    return button;
}

void addResetRoom(QWidget *row)
{
    addResetButton(row, QStringLiteral("resetRoom"))->setEnabled(false);
}

} // namespace vn::pref
