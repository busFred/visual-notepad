// What PrintDialog.cpp and PrintDialogGroups.cpp both build the window's
// choices from.
#pragma once

#include "PrefWidgets.h"
#include "print/PrintDialog.h"

#include <QComboBox>
#include <QLabel>
#include <QVBoxLayout>

#include <type_traits>

namespace vn::print {

// The widgets of one item's choices (the Figures and Tables tab).
inline constexpr char itemControlProperty[] = "printItemControl";
// A row of its list: the item's or group's id.
inline constexpr int itemIdRole = Qt::UserRole + 2;

inline QComboBox *namedCombo(const QString &name)
{
    QComboBox *box = pref::comboBox(170);
    box->setObjectName(name);
    return box;
}

inline pref::Switch *namedSwitch(const QString &name)
{
    auto *box = new pref::Switch;
    box->setObjectName(name);
    return box;
}

// An item's choices take effect for it alone (not through choicesChanged).
template<typename T>
T *itemControl(T *widget)
{
    widget->setProperty(itemControlProperty, true);
    return widget;
}

inline void selectData(QComboBox *combo, const QVariant &value)
{
    const int index = combo->findData(value);
    if (index >= 0)
        combo->setCurrentIndex(index);
}

// Selects the entry with `value`, first adding it (at `at`, labelled `text`) if it is not there.
inline void selectOrAdd(QComboBox *combo, const QVariant &value, const QString &text, int at = -1)
{
    int index = combo->findData(value);
    if (index < 0) {
        index = at < 0 ? combo->count() : at;
        combo->insertItem(index, text, value);
    }
    combo->setCurrentIndex(index);
}

// A note under a row, in the muted colour.
inline QLabel *note(const QString &text)
{
    auto *label = new QLabel(text);
    label->setObjectName(QStringLiteral("PrefMuted"));
    label->setWordWrap(true);
    label->setContentsMargins(pref::rowIndent, 0, 0, 4);
    return label;
}

inline QString pagesText(int pages)
{
    return pages == 1 ? PrintDialog::tr("1 page") : PrintDialog::tr("%1 pages").arg(pages);
}

// A heading and its rows in a box of their own (shown for some items).
inline QVBoxLayout *itemSection(QVBoxLayout *page, const QString &name, const QString &title, bool first, QWidget **box)
{
    *box = new QWidget;
    (*box)->setObjectName(name);
    auto *layout = new QVBoxLayout(*box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    if (!first)
        layout->addSpacing(10);
    layout->addWidget(pref::heading(title));
    page->addWidget(*box);
    return layout;
}

// The reset of an item choice that is one field of ItemChoices: it differs
// from the field's default (ItemChoices()'s), which it goes back to.
template<typename T>
ItemReset fieldReset(T ItemChoices::*field)
{
    const auto asData = [](const T &value) -> QVariant {
        if constexpr (std::is_enum_v<T>)
            return int(value);
        else
            return value;
    };
    return {[field](const ItemChoices &c) { return c.*field != ItemChoices().*field; },
            [field](ItemChoices &c) { c.*field = ItemChoices().*field; },
            [field, asData] { return asData(ItemChoices().*field); }};
}

} // namespace vn::print
