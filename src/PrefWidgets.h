// Building blocks of the Preferences window's look, shared with the windows
// drawn in its style (Print). The style sheet (Theme.cpp) styles them by
// object name: a heading is QLabel#PrefHeading, a row #PrefRow.
#pragma once

#include <QAbstractButton>
#include <QSet>

class QComboBox;
class QLabel;
class QPushButton;
class QToolButton;

namespace vn::pref {

// Left indent of a row under its heading.
inline constexpr int rowIndent = 28;

// Toggle switch. Space (or a click) flips it.
class Switch : public QAbstractButton
{
public:
    explicit Switch(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {40, 22}; }

protected:
    void paintEvent(QPaintEvent *) override;
};

// Re-applies the style sheet after a dynamic property changed.
void repolish(QWidget *w);

// Gives every row label on `page` an Alt+letter that moves focus to its
// control, unique on the page. Prefers the first letter of a word, then any
// letter; letters in `used` are taken.
void assignMnemonics(QWidget *page, QSet<QChar> used);

// A section heading (QLabel#PrefHeading).
QLabel *heading(const QString &text);
// A row (#PrefRow): the label on the left (the control's buddy), the control
// on the right. The label is the row layout's first item.
QWidget *row(const QString &label, QWidget *control);
// A drop-down list 26 px high, as every Preferences list.
QComboBox *comboBox(int minimumWidth = 140);
// A 26 x 26 button (prefSmall) and a push button that takes focus.
QToolButton *smallButton(const QString &text, const QString &name, QWidget *parent = nullptr);
QPushButton *textButton(const QString &text, const QString &name, QWidget *parent = nullptr);

} // namespace vn::pref
