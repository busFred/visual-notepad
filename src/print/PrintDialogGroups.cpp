// The Print window's part for pictures that stand together: the ready-made
// sets' cards, a group's line in the list and its choices, and dragging
// pictures on the page of the preview.
#include "PlainText.h"
#include "Theme.h"
#include "print/PagePreview.h"
#include "print/PrintDialog.h"
#include "print/PrintDialogParts.h"
#include "print/PrintSetCards.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>

namespace vn::print {

namespace {

using Item = MarkdownSource::Item;
using Group = MarkdownSource::Group;

// How long after the last change of a choice the cards are made anew, and
// how long a step of that takes at most, about.
constexpr int setsDelay = 200;
constexpr int setsStep = 10;
// How near the pointer must be to a gap or a side, in pixels.
constexpr qreal gripPixels = 5;
// Dropped in this part of the page's height, a single picture goes to its
// top or its bottom.
constexpr qreal edgeShare = 0.12;
// While something is dragged the page shows what dropping it would print as
// long as laying it out and drawing it takes no longer than this (in
// milliseconds); else, and at once in a document of more pages than this, a
// sketch does.
constexpr int liveLimit = 50;
constexpr int livePages = 40;

// A group in the list: two pictures beside each other.
QIcon groupIcon(qreal ratio)
{
    QPixmap pixmap(QSize(16, 16) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    const QColor color = theme::color(theme::Role::mutedText);
    painter.fillRect(QRectF(1, 4, 6.5, 8), color);
    painter.fillRect(QRectF(8.5, 4, 6.5, 8), color);
    return QIcon(pixmap);
}

QString groupLabel(const Group &group)
{
    const int count = int(group.sideBySide ? group.shown.size() : group.pictures.size());
    if (group.number > 0)
        return PrintDialog::tr("Figure %1").arg(group.number) + QStringLiteral("  ")
               + (count == 1 ? PrintDialog::tr("1 picture") : PrintDialog::tr("%1 pictures").arg(count));
    return count == 1 ? PrintDialog::tr("Group of 1 picture") : PrintDialog::tr("Group of %1 pictures").arg(count);
}

QRectF scaledAbout(const QRectF &rect, const QPointF &centre, qreal factor)
{
    return QRectF(centre - QPointF(rect.width(), rect.height()) * factor / 2, rect.size() * factor);
}

} // namespace

QList<MarkdownSource::Group> PrintDialog::groups() const
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    return markdown ? markdown->groups() : QList<Group>();
}

int PrintDialog::selectedGroup() const
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    if (!markdown || m_selectedItem.isEmpty())
        return -1;
    for (int g = 0; g < markdown->groups().size(); ++g) {
        if (markdown->groups().at(g).id == m_selectedItem)
            return g;
    }
    return -1;
}

// The list's rows: an item each; the pictures of a group under a row of it,
// in the order they print, those taken out of it after.
void PrintDialog::fillItemList()
{
    const QList<Item> all = items();
    const QList<Group> allGroups = groups();
    // As they should be: the group (or -1) and the item (-1: the group's row).
    QList<std::pair<int, int>> rows;
    for (int i = 0; i < all.size(); ++i) {
        const int g = all.at(i).group;
        if (g < 0) {
            rows.append({-1, i});
            continue;
        }
        if (allGroups.at(g).pictures.value(0, -1) != i)
            continue;
        rows.append({g, -1});
        QList<int> order = allGroups.at(g).sideBySide ? allGroups.at(g).shown : QList<int>();
        for (const int picture : allGroups.at(g).pictures) {
            if (!order.contains(picture))
                order.append(picture);
        }
        for (const int picture : std::as_const(order))
            rows.append({g, picture});
    }
    const auto idOf = [&](const std::pair<int, int> &row) {
        return row.second < 0 ? allGroups.at(row.first).id : all.at(row.second).id;
    };
    const auto indent = [](const std::pair<int, int> &row) { return row.first >= 0 && row.second >= 0; };

    bool same = m_itemRows.size() == all.size();
    qsizetype at = 0;
    for (QTreeWidgetItemIterator it(m_itemList); same && *it; ++it, ++at) {
        same = at < rows.size() && (*it)->data(0, itemIdRole).toString() == idOf(rows.at(at))
               && bool((*it)->parent()) == indent(rows.at(at));
    }
    if (!same || at != rows.size()) {
        m_itemList->clear();
        m_itemRows.assign(all.size(), nullptr);
        QTreeWidgetItem *parent = nullptr;
        QList<QTreeWidgetItem *> top;
        for (const std::pair<int, int> &r : std::as_const(rows)) {
            auto *row = new QTreeWidgetItem;
            row->setData(0, itemIdRole, idOf(r));
            row->setForeground(1, theme::color(theme::Role::mutedText));
            row->setForeground(2, theme::color(theme::Role::mutedText));
            if (r.second < 0) {
                row->setIcon(0, groupIcon(m_itemList->devicePixelRatioF()));
                parent = row;
            } else {
                m_itemRows[r.second] = row;
            }
            if (indent(r))
                parent->addChild(row);
            else
                top.append(row);
        }
        m_itemList->addTopLevelItems(top);
        m_itemList->expandAll();
    }
    for (const Group &group : allGroups) {
        if (group.pictures.isEmpty())
            continue;
        QTreeWidgetItem *row = m_itemRows.at(group.pictures.constFirst())->parent();
        const QString label = groupLabel(group);
        const QString page = group.page >= 0 ? tr("p. %1").arg(group.page + 1) : QStringLiteral("…");
        if (row->text(0) != label) {
            row->setText(0, label);
            row->setToolTip(0, plainToolTip(group.caption.isEmpty() ? label : label + QStringLiteral(": ") + group.caption, 4096));
        }
        if (row->text(1) != page)
            row->setText(1, page);
        if (row->text(2) != group.summary) {
            row->setText(2, group.summary);
            row->setToolTip(2, plainToolTip(group.summary, 4096));
        }
    }
}

// Choices --------------------------------------------------------------------

void PrintDialog::buildGroupOptions(QVBoxLayout *page)
{
    const auto combo = [](const QString &name) { return itemControl(namedCombo(name)); };
    const auto toggle = [](const QString &name) { return itemControl(namedSwitch(name)); };
    QVBoxLayout *rows = itemSection(page, QStringLiteral("groupSection"), tr("This group"), true, &m_groupSection);
    // Reset group at the right of the heading.
    QLayoutItem *title = rows->takeAt(0);
    auto *top = new QHBoxLayout;
    top->setContentsMargins(0, 0, 0, 2);
    top->addWidget(title->widget(), 1);
    delete title;
    m_resetGroup = pref::textButton(tr("Reset group"), QStringLiteral("resetGroup"));
    m_resetGroup->setToolTip(tr("This group prints as set for all again, with its pictures in the document's order"));
    top->addWidget(m_resetGroup);
    rows->insertLayout(0, top);
    connect(m_resetGroup, &QPushButton::clicked, this, [this] { resetGroup(m_selectedItem); });

    m_groupLayout = combo(QStringLiteral("groupLayout"));
    m_groupLayout->addItem(tr("Full size"), int(PicturesOnPaper::FullSize));
    m_groupLayout->addItem(tr("While large enough"), int(PicturesOnPaper::LargeEnough));
    m_groupLayout->addItem(tr("Side by side"), int(PicturesOnPaper::SideBySide));
    m_groupLayout->setItemData(0, tr("One below the other"), Qt::ToolTipRole);
    m_groupLayout->setItemData(1, tr("Side by side while large enough"), Qt::ToolTipRole);
    // (What is set for all is kept as that.)
    const auto forAll = [this] { return picturesTogetherFrom(m_together->currentData().toString()); };
    rows->addWidget(withItemReset(pref::row(tr("Layout"), m_groupLayout), m_groupLayout,
                                  {[](const ItemChoices &c) { return c.together.has_value(); },
                                   [](ItemChoices &c) { c.together.reset(); }, [forAll] { return int(forAll()); }}));
    m_groupPerRow = combo(QStringLiteral("groupPerRow"));
    m_groupPerRow->addItem(tr("Automatic"), 0);
    for (int count = 1; count <= 6; ++count)
        m_groupPerRow->addItem(QString::number(count), count);
    rows->addWidget(withItemReset(pref::row(tr("Pictures per row"), m_groupPerRow), m_groupPerRow, fieldReset(&ItemChoices::perRow)));
    m_groupSameHeight = toggle(QStringLiteral("groupSameHeight"));
    m_groupSameHeight->setToolTip(tr("Off: the same width"));
    rows->addWidget(withItemReset(pref::row(tr("Same height in a row"), m_groupSameHeight), m_groupSameHeight,
                                  fieldReset(&ItemChoices::sameHeight)));
    m_groupSpace = combo(QStringLiteral("groupSpace"));
    m_groupSpace->addItem(tr("Narrow"), int(GroupSpace::Narrow));
    m_groupSpace->addItem(tr("Normal"), int(GroupSpace::Normal));
    m_groupSpace->addItem(tr("Wide"), int(GroupSpace::Wide));
    rows->addWidget(withItemReset(pref::row(tr("Space between"), m_groupSpace), m_groupSpace, fieldReset(&ItemChoices::space)));
    m_groupLetters = toggle(QStringLiteral("groupLetters"));
    rows->addWidget(withItemReset(pref::row(tr("Letters (a), (b), …"), m_groupLetters), m_groupLetters,
                                  fieldReset(&ItemChoices::letters)));
    QLabel *how = note(tr("On the page you can drag a picture to another place, or the gap between two."));
    how->setProperty("printNote", QStringLiteral("groupNote")); // (Its object name is its look.)
    rows->addWidget(how);

    connect(m_groupLayout, &QComboBox::currentIndexChanged, this, [this, forAll] {
        const auto value = PicturesOnPaper(m_groupLayout->currentData().toInt());
        const PicturesOnPaper all = forAll();
        editItem([&](ItemChoices &c) { c.together = value == all ? std::nullopt : std::optional(value); });
    });
    connect(m_groupPerRow, &QComboBox::currentIndexChanged, this, [this] {
        const int value = m_groupPerRow->currentData().toInt();
        editItem([value](ItemChoices &c) { c.perRow = value; });
    });
    connect(m_groupSameHeight, &QAbstractButton::toggled, this, [this](bool on) {
        editItem([on](ItemChoices &c) { c.sameHeight = on; });
    });
    connect(m_groupSpace, &QComboBox::currentIndexChanged, this, [this] {
        const auto value = GroupSpace(m_groupSpace->currentData().toInt());
        editItem([value](ItemChoices &c) { c.space = value; });
    });
    connect(m_groupLetters, &QAbstractButton::toggled, this, [this](bool on) {
        editItem([on](ItemChoices &c) { c.letters = on; });
    });
}

void PrintDialog::buildPictureOptions(QVBoxLayout *page)
{
    QVBoxLayout *rows = itemSection(page, QStringLiteral("pictureSection"), tr("In its group"), true, &m_pictureSection);
    m_pictureInGroup = itemControl(namedSwitch(QStringLiteral("pictureInGroup")));
    QWidget *in = pref::row(tr("Beside the others"), m_pictureInGroup);
    m_pictureInGroup->setToolTip(tr("Off: it prints on its own"));
    rows->addWidget(withItemReset(in, m_pictureInGroup,
                                  {[](const ItemChoices &c) { return c.outOfGroup; },
                                   [](ItemChoices &c) { c.outOfGroup = false; }, [] { return true; }}));
    m_picturePlace = itemControl(namedCombo(QStringLiteral("picturePlace")));
    m_picturePlaceRow = pref::row(tr("Place"), m_picturePlace);
    rows->addWidget(m_picturePlaceRow);
    m_pictureNote = note(QString());
    m_pictureNote->setProperty("printNote", QStringLiteral("pictureNote")); // (Its object name is its look.)
    rows->addWidget(m_pictureNote);
    connect(m_pictureInGroup, &QAbstractButton::toggled, this, [this](bool on) {
        const int item = selectedIndex();
        if (!m_showingItem && item >= 0)
            setItemsChoices(on ? putBack(item, -1) : takenOut(item));
    });
    connect(m_picturePlace, &QComboBox::currentIndexChanged, this, [this](int place) {
        const int item = selectedIndex();
        if (!m_showingItem && item >= 0 && place >= 0)
            setItemsChoices(movedTo(item, place));
    });
}

// The chosen group's choices, or those a picture has in its group.
void PrintDialog::showGroupOptions()
{
    const int g = selectedGroup();
    const int index = selectedIndex();
    const QScopedValueRollback<bool> showing(m_showingItem, true);
    const Item item = index >= 0 ? items().at(index) : Item();
    const bool ofGroup = item.group >= 0;
    m_groupSection->setVisible(g >= 0);
    m_pictureSection->setVisible(ofGroup);
    if (ofGroup) {
        const Group group = groups().at(item.group);
        const bool beside = item.placeInGroup >= 0;
        const QSignalBlocker in(m_pictureInGroup);
        const QSignalBlocker place(m_picturePlace);
        m_pictureInGroup->parentWidget()->setVisible(group.sideBySide);
        m_pictureInGroup->setChecked(beside);
        m_picturePlaceRow->setVisible(beside);
        if (beside) {
            const bool letters = groupLettered(item.group);
            m_picturePlace->clear();
            for (int i = 0; i < group.shown.size(); ++i) {
                const QString letter = items().at(group.shown.at(i)).letter;
                m_picturePlace->addItem(letters && !letter.isEmpty() ? tr("%1 (%2)").arg(i + 1).arg(letter) : QString::number(i + 1));
            }
            m_picturePlace->setCurrentIndex(item.placeInGroup);
        }
        const bool inLine = isInLine(item);
        m_pictureNote->setText(inLine ? tr("It is in one line of the text with %1, and prints with it.")
                                            .arg(items().at(index - item.part).name)
                               : !group.sideBySide ? tr("The group prints one picture below the other. Choose the group to change that.")
                               : beside            ? tr("Its letter goes with its place, not with the picture.")
                                                   : tr("It prints on its own, with the choices below."));
    }
    if (g < 0)
        return;

    const Group group = groups().at(g);
    const ItemChoices c = itemChoices(group.id);
    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
    for (QWidget *control : {static_cast<QWidget *>(m_groupLayout), static_cast<QWidget *>(m_groupPerRow),
                             static_cast<QWidget *>(m_groupSameHeight), static_cast<QWidget *>(m_groupSpace),
                             static_cast<QWidget *>(m_groupLetters), static_cast<QWidget *>(m_itemNumber),
                             static_cast<QWidget *>(m_itemWidth), static_cast<QWidget *>(m_itemWhere),
                             static_cast<QWidget *>(m_itemAlign)})
        blockers.push_back(std::make_unique<QSignalBlocker>(control));
    for (QWidget *section : {m_diagramSection, m_fitSection, m_tableLayoutSection})
        section->setVisible(false);
    m_captionSection->setVisible(group.sideBySide);
    m_placeSection->setVisible(group.sideBySide);
    selectData(m_groupLayout, int(c.together.value_or(picturesTogetherFrom(m_together->currentData().toString()))));
    m_groupPerRow->setItemText(0, c.perRow == 0 && group.sideBySide && group.mostPerRow > 0
                                      ? tr("Automatic (%1)").arg(group.mostPerRow) : tr("Automatic"));
    selectData(m_groupPerRow, c.perRow);
    m_groupSameHeight->setChecked(c.sameHeight);
    selectData(m_groupSpace, int(c.space));
    m_groupLetters->setChecked(c.letters);
    for (QWidget *control : {static_cast<QWidget *>(m_groupPerRow), static_cast<QWidget *>(m_groupSameHeight),
                             static_cast<QWidget *>(m_groupSpace), static_cast<QWidget *>(m_groupLetters)})
        control->parentWidget()->setVisible(group.sideBySide);
    for (QLabel *label : m_groupSection->findChildren<QLabel *>()) {
        if (label->property("printNote").toString() == QLatin1String("groupNote"))
            label->setVisible(group.sideBySide);
    }
    bool changed = !c.isDefault() && !(ItemChoices{.id = c.id, .caption = c.caption, .members = c.members} == c);
    for (const int picture : group.pictures) {
        const ItemChoices own = itemChoices(items().at(picture).id);
        changed = changed || own.outOfGroup || own.width != FigureWidth::Automatic;
    }
    m_resetGroup->setEnabled(changed);

    // Caption, number, size and place: the controls a single picture has.
    const bool newItem = m_shownItem != group.id;
    m_shownItem = group.id;
    m_itemCaption->setPlaceholderText({});
    if (newItem || !m_itemCaption->hasFocus())
        m_itemCaption->setText(c.caption.value_or(QString()));
    m_captionNote->setText(tr("A text for the whole group, under it. It is only for printing."));
    const bool numbered = m_numberFigures && m_numberFigures->isChecked();
    m_numberRow->setVisible(true);
    m_itemNumber->setItemText(0, numbered ? tr("As set for all (on)") : tr("As set for all (off)"));
    m_itemNumber->setCurrentIndex(m_itemNumber->findData(c.number ? (*c.number ? 1 : 0) : -1));
    for (int i = 1; i < m_itemWidth->count(); ++i) {
        const int percent = m_itemWidth->itemData(i).toInt();
        m_itemWidth->setItemText(i, percent > 0 ? tr("%1% of the line").arg(percent) : tr("Full line"));
    }
    m_itemWidth->setItemText(0, tr("Automatic"));
    if (c.width == FigureWidth::Percent) {
        int at = 1;
        while (at < m_itemWidth->count() - 1 && m_itemWidth->itemData(at).toInt() < c.widthPercent)
            ++at;
        selectOrAdd(m_itemWidth, c.widthPercent, tr("%1% of the line").arg(c.widthPercent), at);
    } else {
        selectData(m_itemWidth, c.width == FigureWidth::Full ? -1 : 0);
    }
    m_whereRow->setVisible(true);
    selectData(m_itemWhere, int(c.where));
    m_aroundRow->setVisible(false);
    m_alignRow->setVisible(true);
    m_itemAlign->setEnabled(true);
    selectData(m_itemAlign, int(group.align));
    m_alignNote->setVisible(false);
    refreshResets();
}

bool PrintDialog::groupLettered(int group) const
{
    return itemChoices(groups().at(group).id).letters;
}

void PrintDialog::resetGroup(const QString &id)
{
    for (const Group &group : groups()) {
        if (group.id != id)
            continue;
        QList<ItemChoices> changes;
        ItemChoices c;
        c.id = id;
        c.caption = itemChoices(id).caption;
        changes.append(c);
        for (const int picture : group.pictures) {
            ItemChoices own = itemChoices(items().at(picture).id);
            own.outOfGroup = false;
            own.width = ItemChoices().width;
            own.widthPercent = ItemChoices().widthPercent;
            changes.append(own);
        }
        setItemsChoices(changes);
        return;
    }
}

QList<ItemChoices> PrintDialog::movedTo(int item, int place) const
{
    const Item moved = items().at(item);
    if (moved.group < 0)
        return {};
    const Group group = groups().at(moved.group);
    // Among those shown; the ones taken out keep their places between them.
    QList<int> order = group.shown;
    const qsizetype from = order.indexOf(item);
    if (from < 0 || place < 0 || place >= order.size() || place == from)
        return {};
    order.move(from, place);
    ItemChoices c = itemChoices(group.id);
    c.order.clear();
    for (const int picture : std::as_const(order))
        c.order.append(items().at(picture).id);
    for (qsizetype i = 0; i < group.pictures.size(); ++i) {
        if (const QString id = items().at(group.pictures.at(i)).id; !c.order.contains(id)) {
            const qsizetype before = i == 0 ? -1 : c.order.indexOf(items().at(group.pictures.at(i - 1)).id);
            c.order.insert(before + 1, id);
        }
    }
    if (order == group.pictures)
        c.order.clear();
    return {c};
}

QList<ItemChoices> PrintDialog::takenOut(int item) const
{
    ItemChoices c = itemChoices(items().at(item).id);
    c.outOfGroup = true;
    // (A width in the group is a part of a row, alone of the line.)
    c.width = ItemChoices().width;
    c.widthPercent = ItemChoices().widthPercent;
    return {c};
}

QList<ItemChoices> PrintDialog::putBack(int item, int place) const
{
    ItemChoices c = itemChoices(items().at(item).id);
    c.outOfGroup = false;
    c.width = ItemChoices().width;
    c.widthPercent = ItemChoices().widthPercent;
    const int g = items().at(item).group;
    if (place < 0 || g < 0)
        return {c};
    // At a place of its own among those shown now.
    const Group group = groups().at(g);
    ItemChoices order = itemChoices(group.id);
    order.order.clear();
    for (const int picture : group.shown)
        order.order.append(items().at(picture).id);
    order.order.insert(qMin<qsizetype>(place, order.order.size()), c.id);
    for (const int picture : group.pictures) {
        if (const QString id = items().at(picture).id; !order.order.contains(id))
            order.order.append(id);
    }
    return {c, order};
}

QList<ItemChoices> PrintDialog::gapMoved(int left, int right, qreal by) const
{
    const QList<Item> all = items();
    const Item &a = all.at(left);
    const Item &b = all.at(right);
    if (a.group < 0 || a.group != b.group || a.groupRow != b.groupRow || a.groupRow < 0)
        return {};
    const Group group = groups().at(a.group);
    QList<int> row;
    for (const int picture : group.shown) {
        if (all.at(picture).groupRow == a.groupRow)
            row.append(picture);
    }
    const qreal gap = MarkdownSource::groupGaps[int(itemChoices(group.id).space)];
    const qreal space = qMax<qreal>(1, group.width - gap * (row.size() - 1));
    const auto percentOf = [&](int picture) { return qRound(100 * all.at(picture).rect.width() / space); };
    constexpr int least = 10; // (together::leastShare)
    const int both = percentOf(left) + percentOf(right);
    if (both < 2 * least)
        return {};
    const int first = qBound(least, qRound(100 * (a.rect.width() / space + by)), both - least);
    if (first == percentOf(left))
        return {};
    // All of the row by choice then: the others keep their widths.
    QList<ItemChoices> changes;
    for (const int picture : std::as_const(row)) {
        ItemChoices c = itemChoices(all.at(picture).id);
        c.width = FigureWidth::Percent;
        c.widthPercent = qBound(5, picture == left ? first : picture == right ? both - first : percentOf(picture), 95);
        changes.append(c);
    }
    return changes;
}

QList<ItemChoices> PrintDialog::widened(int item, int percent) const
{
    ItemChoices c = itemChoices(items().at(item).id);
    c.width = percent >= 100 ? FigureWidth::Full : FigureWidth::Percent;
    c.widthPercent = percent >= 100 ? ItemChoices().widthPercent : qMax(5, percent);
    return {c};
}

// The page -------------------------------------------------------------------

QPointF PrintDialog::contentOrigin() const
{
    // The content area's top-left (a sideways page's own).
    if (const std::optional<QMarginsF> sideways = source().sidewaysMargins(m_previewPage))
        return QPointF(sideways->left(), sideways->top());
    return m_setup.contentRect().topLeft();
}

// In a line of the text with other pictures, whose first one's choices are
// theirs (while its group prints one below the other).
bool PrintDialog::isInLine(const MarkdownSource::Item &item) const
{
    return item.part > 0 && item.placeInGroup < 0 && !groups().at(item.group).sideBySide;
}

PrintDialog::PageHit PrintDialog::hitAt(const QPointF &at) const
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    if (!markdown || &source() != m_source.get() || m_busy)
        return {};
    // Dragging is of the Figures and Tables tab (there the list shows what
    // it did); elsewhere a click only chooses.
    const bool drags = m_tabs->currentIndex() == 1;
    const qreal grip = gripPixels / m_preview->scale();
    const QList<Item> &all = markdown->items();
    if (drags) {
        for (const MarkdownSource::Gap &gap : markdown->gapsOn(m_previewPage)) {
            const qreal more = qMax<qreal>(0, grip - gap.rect.width() / 2);
            if (gap.rect.adjusted(-more, 0, more, 0).contains(at))
                return {DragKind::Gap, gap.left, gap.right, 1};
        }
        for (int i = 0; i < all.size(); ++i) {
            const Item &item = all.at(i);
            if (item.page != m_previewPage || item.kind == Item::Kind::Table || item.placeInGroup >= 0 || isInLine(item))
                continue;
            if (at.y() < item.rect.top() || at.y() > item.rect.bottom())
                continue;
            for (const qreal side : {1.0, -1.0}) {
                if (qAbs(at.x() - (side > 0 ? item.rect.right() : item.rect.left())) <= grip)
                    return {DragKind::Side, i, -1, side};
            }
        }
    }
    for (int i = 0; i < all.size(); ++i) {
        const Item &item = all.at(i);
        if (item.page != m_previewPage || !item.rect.contains(at))
            continue;
        const bool moves = drags && item.kind != Item::Kind::Table && !isInLine(item);
        return {moves ? DragKind::Picture : DragKind::None, i, -1, 1};
    }
    return {};
}

void PrintDialog::pagePointer(QEvent::Type type, const QPointF &paper)
{
    const QPointF at = paper - contentOrigin();
    const bool pressed = QApplication::mouseButtons() & Qt::LeftButton;
    switch (type) {
    case QEvent::MouseButtonPress: {
        stopDrag();
        m_dragCancelled = false;
        const PageHit hit = hitAt(at);
        if (hit.item < 0)
            return;
        // Chosen in the list, in its tab: a gap's group, unless a picture of
        // it is chosen already.
        const Item item = items().at(hit.item);
        if (m_tabs->currentIndex() != 1)
            m_tabs->setCurrentIndex(1);
        if (hit.kind == DragKind::Gap) {
            const int now = selectedIndex();
            if (now < 0 || items().at(now).group != item.group)
                selectItem(groups().at(item.group).id);
        } else {
            selectItem(item.id);
        }
        if (hit.kind != DragKind::None)
            m_drag = PageDrag{.hit = hit, .from = at, .at = at};
        return;
    }
    case QEvent::MouseMove: {
        if (m_dragCancelled && pressed)
            return;
        if (m_drag) {
            if (!m_drag->moving
                && (at - m_drag->from).manhattanLength() * m_preview->scale() < QApplication::startDragDistance())
                return;
            if (!m_drag->moving) {
                m_drag->moving = true;
                m_preview->invalidate(); // (Without the outline.)
                m_preview->setCursor(m_drag->hit.kind == DragKind::Picture ? Qt::ClosedHandCursor
                                     : m_drag->hit.kind == DragKind::Gap   ? Qt::SplitHCursor
                                                                           : Qt::SizeHorCursor);
            }
            dragTo(at);
            return;
        }
        const PageHit hit = hitAt(at);
        if (hit.item < 0)
            m_preview->unsetCursor();
        else
            m_preview->setCursor(hit.kind == DragKind::Gap       ? Qt::SplitHCursor
                                 : hit.kind == DragKind::Side    ? Qt::SizeHorCursor
                                 : hit.kind == DragKind::Picture ? Qt::OpenHandCursor
                                                                 : Qt::PointingHandCursor);
        return;
    }
    case QEvent::MouseButtonRelease: {
        m_dragCancelled = false;
        if (!m_drag)
            return;
        const PageDrag done = *m_drag;
        stopDrag();
        if (done.moving && !done.choices.isEmpty())
            setItemsChoices(done.choices); // (One step.)
        m_preview->setCursor(Qt::ArrowCursor);
        return;
    }
    default: // The pointer is gone.
        if (!m_drag)
            m_preview->unsetCursor();
        return;
    }
}

void PrintDialog::stopDrag()
{
    if (!m_drag)
        return;
    const bool moving = m_drag->moving;
    m_drag.reset();
    if (!moving)
        return;
    m_preview->unsetCursor();
    m_preview->invalidate();
    updateStatus();
}

// The pointer dragging something is at `at`: what dropping it here would
// choose, and a sketch of that.
void PrintDialog::dragTo(const QPointF &at)
{
    auto *markdown = dynamic_cast<MarkdownSource *>(m_source.get());
    if (!markdown || !m_drag)
        return;
    PageDrag &drag = *m_drag;
    drag.at = at;
    drag.choices.clear();
    drag.places.clear();
    drag.cover = {};
    drag.mark = {};
    drag.loose = false;
    drag.hint.clear();
    const QList<Item> &all = markdown->items();
    const Item &item = all.at(drag.hit.item);
    const QRectF content(QPointF(), m_setup.contentRect().size());
    const auto settingsWith = [this](const QList<ItemChoices> &choices) {
        PrintSettings s = settings();
        for (const ItemChoices &c : choices)
            s.items = withChoices(s.items, c);
        return s;
    };
    // The group as it would be laid out with the choices.
    const auto sketch = [&](int g, const QList<ItemChoices> &choices) {
        const Group &group = markdown->groups().at(g);
        const QList<QRectF> rects = markdown->groupSketch(g, m_previewPage, markdownOptions(settingsWith(choices), m_setup));
        for (const Group::Part &part : group.parts)
            drag.cover |= part.page == m_previewPage ? part.rect : QRectF();
        for (int i = 0; i < rects.size(); ++i) {
            if (!rects.at(i).isEmpty())
                drag.places.append({group.pictures.at(i), rects.at(i)});
        }
    };

    if (drag.hit.kind == DragKind::Gap) {
        const Group &group = markdown->groups().at(item.group);
        drag.choices = gapMoved(drag.hit.item, drag.hit.right, (at.x() - drag.from.x()) / qMax<qreal>(1, group.width));
        sketch(item.group, drag.choices);
        for (const ItemChoices &c : std::as_const(drag.choices)) {
            if (c.id == item.id)
                drag.hint = tr("%1% and %2% of the row").arg(c.widthPercent)
                                .arg([&] {
                                    for (const ItemChoices &other : std::as_const(drag.choices)) {
                                        if (other.id == all.at(drag.hit.right).id)
                                            return other.widthPercent;
                                    }
                                    return 0;
                                }());
        }
    } else if (drag.hit.kind == DragKind::Side) {
        // From the side it stands at (both, in the middle).
        const qreal column = qMax<qreal>(1, markdown->columnWidth());
        const bool middle = item.around == TextAround::None && item.align == ItemAlign::Centre;
        const qreal more = (at.x() - drag.from.x()) * drag.hit.side * (middle ? 2 : 1);
        const int percent = qBound(5, qRound(100 * (item.rect.width() + more) / column), 100);
        if (percent != qRound(100 * item.rect.width() / column))
            drag.choices = widened(drag.hit.item, percent);
        const qreal width = column * percent / 100;
        QRectF rect(item.rect.topLeft(), QSizeF(width, width * item.rect.height() / qMax<qreal>(1, item.rect.width())));
        const bool right = item.around == TextAround::WrapRight || (item.around == TextAround::None && item.align == ItemAlign::Right);
        if (middle)
            rect.moveLeft(item.rect.center().x() - width / 2);
        else if (right)
            rect.moveRight(item.rect.right());
        drag.cover = item.rect;
        drag.places = {{drag.hit.item, rect}};
        drag.hint = percent >= 100 ? tr("Full line") : tr("%1% of the line").arg(percent);
    } else {
        const Group *group = item.group >= 0 && markdown->groups().at(item.group).sideBySide ? &markdown->groups().at(item.group) : nullptr;
        // Over the group (with some room): the picture of it nearest to the
        // pointer; dropped there, it takes its place.
        bool over = false;
        int place = -1;
        if (group) {
            for (const Group::Part &part : group->parts)
                over = over || (part.page == m_previewPage && part.rect.adjusted(-6, -6, 6, 6).contains(at));
            qreal nearest = std::numeric_limits<qreal>::max();
            for (int i = 0; over && i < group->shown.size(); ++i) {
                const Item &other = all.at(group->shown.at(i));
                if (other.page != m_previewPage)
                    continue;
                const QPointF to(qBound(other.rect.left(), at.x(), other.rect.right()), qBound(other.rect.top(), at.y(), other.rect.bottom()));
                if (const qreal far = QLineF(at, to).length(); far < nearest) {
                    nearest = far;
                    place = i;
                }
            }
        }
        const bool beside = item.placeInGroup >= 0;
        drag.loose = true;
        if (over && beside) {
            drag.choices = movedTo(drag.hit.item, place);
            sketch(item.group, drag.choices);
            drag.hint = place == item.placeInGroup ? QString() : tr("Drop it here: it takes place %1").arg(place + 1);
        } else if (over) {
            drag.choices = putBack(drag.hit.item, place);
            sketch(item.group, drag.choices);
            drag.hint = tr("Drop it here: it stands beside the others again");
        } else if (beside) {
            drag.choices = takenOut(drag.hit.item);
            sketch(item.group, drag.choices);
            drag.hint = tr("Drop it here: it prints on its own");
        } else {
            const FigurePlace now = itemChoices(item.id).where;
            const FigurePlace where = at.y() < content.height() * edgeShare         ? FigurePlace::Top
                                      : at.y() > content.height() * (1 - edgeShare) ? FigurePlace::Bottom
                                      : now == FigurePlace::OwnPage                 ? now
                                                                                    : FigurePlace::InText;
            if (where == FigurePlace::Top || where == FigurePlace::Bottom) {
                drag.mark = QRectF(item.rect.left(), where == FigurePlace::Top ? 0 : content.height() - 3, item.rect.width(), 3);
                drag.hint = where == FigurePlace::Top ? tr("Drop it here: at the top of the page")
                                                      : tr("Drop it here: at the bottom of the page");
            } else if (now != where) {
                drag.hint = tr("Drop it here: where it is in the text");
            }
            if (where != now) {
                ItemChoices c = itemChoices(item.id);
                c.where = where;
                drag.choices = {c};
            }
        }
    }
    // The page itself as it would be, laid out beside the window's own.
    if (drag.choices.isEmpty() || markdown->pageCount() > livePages) {
        drag.page = {};
        drag.pageOf.clear();
    } else if (!drag.slow && drag.choices != drag.pageOf) {
        QElapsedTimer timer;
        timer.start();
        const MarkdownSource::Options options = markdownOptions(settingsWith(drag.choices), m_setup);
        if (drag.source)
            drag.source->setOptions(options);
        else
            drag.source = std::make_shared<MarkdownSource>(m_document.text, options);
        drag.source->beginPaginate(m_setup.contentRect().size());
        drag.page = {};
        if (drag.source->paginateMore(liveLimit) && m_previewPage < drag.source->pageCount() && timer.elapsed() < liveLimit) {
            drag.page = renderPage(m_setup, m_document.info, *drag.source, m_previewPage,
                                   qRound(m_preview->pageRect().width() * m_preview->devicePixelRatioF()));
            drag.pageOf = drag.choices;
        }
        drag.slow = drag.page.isNull();
        // (The first time everything is made; if that was slow, so may the
        // next be: the sketch then, rather than a pointer that lags.)
        if (timer.elapsed() > 2 * liveLimit)
            drag.slow = true;
    }
    if (drag.slow && drag.choices != drag.pageOf)
        drag.page = {};
    m_status->setText(drag.hint);
    m_status->setVisible(!drag.hint.isEmpty());
    m_preview->update();
}

// Over the page: the grips of a chosen group's gaps, or while something is
// dragged the sketch of what dropping it would make.
void PrintDialog::paintOverPage(QPainter &painter)
{
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    if (!markdown || m_tabs->currentIndex() != 1 || &source() != m_source.get())
        return;
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QPointF origin = contentOrigin();
    const auto place = [&](const QRectF &content) { return m_preview->toWidget(content.translated(origin)); };
    const QColor accent = theme::color(theme::Role::switchOn);
    if (!m_drag || !m_drag->moving) {
        const int index = selectedIndex();
        const int chosen = index >= 0 ? markdown->items().at(index).group : selectedGroup();
        for (const MarkdownSource::Gap &gap : markdown->gapsOn(m_previewPage)) {
            if (chosen < 0 || markdown->items().at(gap.left).group != chosen)
                continue;
            const QRectF at = place(gap.rect);
            const QRectF grip(at.center().x() - 2.5, at.center().y() - qMin<qreal>(14, at.height() / 4), 5,
                              2 * qMin<qreal>(14, at.height() / 4));
            painter.setPen(QPen(theme::color(theme::Role::surface), 1));
            painter.setBrush(accent);
            painter.drawRoundedRect(grip, 2.5, 2.5);
        }
        return;
    }
    const PageDrag &drag = *m_drag;
    const qreal pixels = m_preview->imageScale();
    const auto picture = [&](int item, const QRectF &to, qreal opacity) {
        const Item &from = markdown->items().at(item);
        painter.setOpacity(opacity);
        if (from.page == m_previewPage && !from.rect.isEmpty()) {
            const QRectF source(QPointF(from.rect.topLeft() + origin) * pixels, from.rect.size() * pixels);
            painter.drawImage(to, m_preview->image(), source);
        } else {
            painter.fillRect(to, theme::color(theme::Role::codeBlock)); // (Of another page.)
        }
        painter.setOpacity(1);
    };
    if (!drag.page.isNull()) {
        painter.drawImage(QRectF(m_preview->pageRect()), drag.page);
        painter.setPen(QPen(accent, 1.5));
        painter.setBrush(Qt::NoBrush);
        for (const int item : {drag.hit.item, drag.hit.right}) {
            if (item < 0 || item >= drag.source->items().size())
                continue;
            if (const Item &there = drag.source->items().at(item); there.page == m_previewPage && !there.rect.isEmpty())
                painter.drawRect(place(there.rect));
        }
    }
    // (Paper is white in every theme, as renderPage has it.)
    if (!drag.cover.isEmpty() && drag.page.isNull())
        painter.fillRect(place(drag.cover).adjusted(-1, -1, 1, 1), Qt::white);
    for (const auto &[item, rect] : drag.page.isNull() ? drag.places : QList<std::pair<int, QRectF>>()) {
        const QRectF to = place(rect);
        const bool dragged = drag.loose && item == drag.hit.item;
        picture(item, to, dragged ? 0.35 : 1);
        if (dragged || (!drag.loose && (item == drag.hit.item || item == drag.hit.right))) {
            painter.setPen(QPen(accent, 1.5));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(to);
        }
    }
    if (!drag.mark.isEmpty() && drag.page.isNull())
        painter.fillRect(place(drag.mark), accent);
    if (drag.loose) {
        // The picture itself goes with the pointer, smaller.
        const QRectF from = place(markdown->items().at(drag.hit.item).rect);
        const qreal factor = qMin<qreal>(0.6, 160 / qMax(from.width(), from.height()));
        const QPointF at = place(QRectF(drag.at, QSizeF())).topLeft();
        const QRectF to = scaledAbout(from, at, factor);
        picture(drag.hit.item, to, 0.85);
        painter.setPen(QPen(accent, 1.5));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(to);
    }
}

// What can be dragged, by key while the page has the focus: the chosen
// picture one per cent wider or narrower (Left, Right), and to another
// place in its group (with Alt). A key held down is one step.
bool PrintDialog::pageKey(QKeyEvent *event)
{
    const auto finish = [this] {
        if (std::exchange(m_pageKeyChanged, false))
            endStep();
    };
    if (!event) {
        finish(); // The focus is gone.
        return true;
    }
    if (event->type() == QEvent::KeyRelease) {
        if (!event->isAutoRepeat())
            finish();
        return false;
    }
    if (event->key() == Qt::Key_Escape && m_drag && m_drag->moving) {
        stopDrag();
        m_dragCancelled = true;
        return true;
    }
    const int index = selectedIndex();
    const bool left = event->key() == Qt::Key_Left;
    if ((!left && event->key() != Qt::Key_Right) || index < 0 || m_drag || m_busy || m_tabs->currentIndex() != 1)
        return false;
    const Item item = items().at(index);
    const Qt::KeyboardModifiers with = event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
    if (item.page < 0 || item.kind == Item::Kind::Table || isInLine(item))
        return false;
    QList<ItemChoices> choices;
    if (with == Qt::AltModifier && item.placeInGroup >= 0) {
        choices = movedTo(index, item.placeInGroup + (left ? -1 : 1));
    } else if (with != Qt::NoModifier) {
        return false;
    } else if (item.placeInGroup >= 0) {
        // Against the next one of its row, the last one against the one before.
        const Group group = groups().at(item.group);
        const auto inRow = [&](int place) {
            return place >= 0 && place < group.shown.size() && items().at(group.shown.at(place)).groupRow == item.groupRow;
        };
        if (inRow(item.placeInGroup + 1))
            choices = gapMoved(index, group.shown.at(item.placeInGroup + 1), left ? -0.01 : 0.01);
        else if (inRow(item.placeInGroup - 1))
            choices = gapMoved(group.shown.at(item.placeInGroup - 1), index, left ? 0.01 : -0.01);
    } else {
        const int percent = qBound(5, item.widthPercent + (left ? -1 : 1), 100);
        if (percent != item.widthPercent)
            choices = widened(index, percent);
    }
    if (!choices.isEmpty()) {
        m_pageKeyChanged = true;
        setItemsChoices(choices, false);
    }
    return true;
}

// The sets -------------------------------------------------------------------

PageSetup PrintDialog::setupFor(const PrintSettings &settings) const
{
    // (A set changes the margins alone.)
    PageSetup page = m_setup;
    page.margins = marginsFromId(settings.margins);
    return page;
}

void PrintDialog::updateSets()
{
    if (!m_setsSection || !m_setsTimer)
        return;
    const auto *markdown = dynamic_cast<const MarkdownSource *>(m_source.get());
    // Without pictures that stand together, the first two sets are the same.
    const bool any = markdown && !markdown->groups().isEmpty();
    m_setsSection->setVisible(any);
    m_togetherRow->setVisible(any);
    if (!any) {
        m_setsTimer->stop();
        m_setSource.reset();
        m_setMaking = -1;
        return;
    }
    const PrintSettings now = settings();
    const std::optional<PrintSet> chosen = setOf(now);
    for (const SetCard &card : std::as_const(m_setCards))
        card.card->setChecked(chosen == card.card->set());
    // Their pages wait for the window's own.
    if (m_busy || !laidOut() || !m_source->isComplete())
        return;
    bool wanted = false;
    for (int i = 0; i < m_setCards.size(); ++i) {
        SetCard &card = m_setCards[i];
        const PrintSettings with = withSet(now, card.card->set());
        const PageSetup page = setupFor(with);
        const MarkdownSource::Options options = markdownOptions(with, page);
        const bool same = card.options == options && card.page.contentRect() == page.contentRect()
                          && card.page.paperSize() == page.paperSize() && card.page.header == page.header
                          && card.page.footer == page.footer;
        if (!same || (card.about && !markdown->isPending())) {
            card.options = options;
            card.page = page;
            card.wanted = true;
            card.card->setPages(card.card->pages(), QStringLiteral("…"));
            if (m_setMaking == i) {
                m_setMaking = -1;
                m_setSource.reset();
            }
        }
        wanted = wanted || card.wanted;
    }
    if (wanted)
        m_setsTimer->start(setsDelay);
}

bool PrintDialog::setCardsReady() const
{
    return std::none_of(m_setCards.cbegin(), m_setCards.cend(), [](const SetCard &card) {
        return card.wanted || card.card->countText().isEmpty();
    });
}

void PrintDialog::setCardsStep()
{
    // (Never while the window has its own pages to lay out, or something is
    // being dragged: updateSets starts it again after.)
    if (m_busy || !m_source || !m_source->isComplete() || !laidOut()) {
        m_setsTimer->stop();
        return;
    }
    if (m_drag) {
        m_setsTimer->setInterval(setsDelay); // (Not spinning meanwhile.)
        return;
    }
    m_setsTimer->setInterval(0);
    if (m_setMaking < 0) {
        for (int i = 0; i < m_setCards.size() && m_setMaking < 0; ++i) {
            if (m_setCards.at(i).wanted)
                m_setMaking = i;
        }
        m_setPages.clear();
        m_setSource.reset();
        if (m_setMaking < 0) {
            m_setsTimer->stop();
            return;
        }
    }
    SetCard &card = m_setCards[m_setMaking];
    // The window's own pages, if they are this set's.
    const auto *own = dynamic_cast<const MarkdownSource *>(m_source.get());
    const MarkdownSource *made = own && own->options() == card.options ? own : m_setSource.get();
    if (!made) {
        m_setPages.clear();
        m_setSource = std::make_unique<MarkdownSource>(m_document.text, card.options);
        m_setSource->beginPaginate(card.page.contentRect().size());
        return;
    }
    if (made != own && !m_setSource->paginateMore(setsStep))
        return;
    const int count = made->pageCount();
    if (m_setPages.size() < qMin(count, PrintSetCard::mostPages)) {
        // One small page a step.
        const int page = int(m_setPages.size());
        const QSizeF paper = pagePaper(card.page, *made, page);
        const QSizeF size = paper.scaled(QSizeF(PrintSetCard::pageRoom(count)), Qt::KeepAspectRatio);
        QImage image = renderPage(card.page, m_document.info, *made, page, qMax(1, qRound(size.width() * devicePixelRatioF())));
        m_setPages.append(image);
        return;
    }
    // A diagram or picture that is not in yet may change how many they are.
    card.about = made->isPending();
    card.wanted = false;
    card.card->setPages(m_setPages, card.about ? tr("about %1").arg(pagesText(count)) : pagesText(count));
    m_setMaking = -1;
    m_setSource.reset();
}

} // namespace vn::print
