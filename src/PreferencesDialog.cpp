#include "PreferencesDialog.h"

#include "Commands.h"
#include "CustomizeColorsDialog.h"
#include "DocumentTab.h"
#include "Encodings.h"
#include "PrefWidgets.h"
#include "Settings.h"
#include "Theme.h"
#include "TouchScrollArea.h"
#include "editor/ReadControls.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QCloseEvent>
#include <QComboBox>
#include <QFontDialog>
#include <QFontInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

namespace vn {

using pref::assignMnemonics;
using pref::repolish;
using pref::rowIndent;
using pref::smallButton;
using pref::Switch;
using pref::textButton;

struct PreferencesDialog::ComboItem
{
    QString text;
    QVariant value;
};

namespace {

QPointer<PreferencesDialog> s_instance;

// A read-only input that acts like a button.
class ClickableLineEdit : public QLineEdit
{
public:
    using QLineEdit::QLineEdit;
    std::function<void()> onClicked;

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        QLineEdit::mousePressEvent(event);
        if (onClicked)
            onClicked();
    }
};

// The width of Scroll's text: 0 (the whole window) or 50 to 140. Stepping
// skips the gap between them, so the arrows can reach "Full window" again.
class ScrollCharsSpin : public QSpinBox
{
public:
    static constexpr int least = 50;
    static constexpr int most = 140;

    ScrollCharsSpin()
    {
        setRange(0, most);
        setSingleStep(5);
    }

    void stepBy(int steps) override
    {
        if (value() == 0 && steps > 0)
            setValue(least);
        else if (steps < 0 && value() <= least)
            setValue(0);
        else
            QSpinBox::stepBy(steps);
    }
};

} // namespace

// Shows a shortcut and records a new one when clicked: the next key
// combination wins, and Ctrl+K waits for a second step.
class ShortcutCell : public QPushButton
{
public:
    explicit ShortcutCell(QWidget *parent)
        : QPushButton(parent)
    {
        setProperty("shortcutCell", true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        connect(this, &QAbstractButton::clicked, this, [this] { startCapture(); });
    }

    // An empty list is sent when the user clears the shortcut.
    std::function<void(const QList<QKeySequence> &)> onAssign;

    void setShortcut(const QString &text, bool modified)
    {
        m_idleText = text.isEmpty() ? QStringLiteral("—") : text;
        setProperty("empty", text.isEmpty());
        setProperty("modified", modified);
        if (!m_capturing)
            setText(m_idleText);
        repolish(this);
    }

    bool capturing() const { return m_capturing; }

protected:
    bool event(QEvent *e) override
    {
        if (m_capturing) {
            if (e->type() == QEvent::ShortcutOverride) {
                e->accept();
                return true;
            }
            if (e->type() == QEvent::KeyPress) {
                handleKey(static_cast<QKeyEvent *>(e));
                return true;
            }
        }
        return QPushButton::event(e);
    }

    void focusOutEvent(QFocusEvent *e) override
    {
        stopCapture();
        QPushButton::focusOutEvent(e);
    }

private:
    static bool isModifierKey(int key)
    {
        switch (key) {
        case Qt::Key_Control:
        case Qt::Key_Shift:
        case Qt::Key_Alt:
        case Qt::Key_AltGr:
        case Qt::Key_Meta:
        case Qt::Key_Super_L:
        case Qt::Key_Super_R:
        case Qt::Key_Hyper_L:
        case Qt::Key_Hyper_R:
        case Qt::Key_CapsLock:
        case Qt::Key_NumLock:
        case Qt::Key_ScrollLock:
        case Qt::Key_unknown:
            return true;
        default:
            return false;
        }
    }

    void startCapture()
    {
        m_capturing = true;
        m_first.reset();
        setText(tr("Press keys…"));
        setProperty("capturing", true);
        repolish(this);
        setFocus();
    }

    void stopCapture()
    {
        if (!m_capturing)
            return;
        m_capturing = false;
        m_first.reset();
        setText(m_idleText);
        setProperty("capturing", false);
        repolish(this);
    }

    void commit(const QList<QKeySequence> &keys)
    {
        stopCapture();
        if (onAssign)
            onAssign(keys);
    }

    void handleKey(QKeyEvent *e)
    {
        const int key = e->key();
        if (isModifierKey(key))
            return;
        const Qt::KeyboardModifiers mods =
            e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        const QKeyCombination combo(mods, Qt::Key(key));

        if (m_first) {
            commit({QKeySequence(*m_first, combo)});
            return;
        }
        if (mods == Qt::NoModifier) {
            if (key == Qt::Key_Escape) {
                stopCapture();
                return;
            }
            if (key == Qt::Key_Backspace || key == Qt::Key_Delete) {
                commit({});
                return;
            }
        }
        if (combo == QKeyCombination(Qt::ControlModifier, Qt::Key_K)) {
            m_first = combo;
            setText(QKeySequence(combo).toString(QKeySequence::NativeText) + QStringLiteral(", …"));
            return;
        }
        commit({QKeySequence(combo)});
    }

    bool m_capturing = false;
    std::optional<QKeyCombination> m_first;
    QString m_idleText;
};

namespace {

// Unbinds, on the other commands, every sequence that clashes with id's own;
// their remaining shortcuts are kept.
void removeConflictingShortcuts(const QString &id)
{
    QHash<QString, QList<QKeySequence>> remaining;
    for (const ShortcutConflict &conflict : shortcutConflicts(id)) {
        if (!remaining.contains(conflict.otherId))
            remaining.insert(conflict.otherId, shortcutsFor(conflict.otherId));
        remaining[conflict.otherId].removeAll(conflict.theirs);
    }
    for (auto it = remaining.cbegin(); it != remaining.cend(); ++it)
        Settings::instance().setShortcutOverride(it.key(), it.value());
}

QStringList registryCategories()
{
    QStringList categories;
    for (const Command &c : commands()) {
        if (!categories.contains(c.category))
            categories.append(c.category);
    }
    return categories;
}

} // namespace

PreferencesDialog::PreferencesDialog(QWidget *parent)
    : QDialog(parent, Qt::Window)
{
    setObjectName(QStringLiteral("PreferencesDialog"));
    setWindowTitle(tr("Visual Notepad Preferences"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 12, 12, 12);
    outer->setSpacing(10);

    auto *frame = new QFrame(this);
    frame->setObjectName(QStringLiteral("PrefFrame"));
    auto *frameLayout = new QHBoxLayout(frame);
    frameLayout->setContentsMargins(1, 1, 1, 1);
    frameLayout->setSpacing(0);

    m_categories = new QListWidget(frame);
    touch::enableKineticScrolling(m_categories);
    m_categories->setObjectName(QStringLiteral("PrefCategories"));
    m_categories->setFixedWidth(110);
    m_categories->setFrameShape(QFrame::NoFrame);
    m_categories->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_stack = new QStackedWidget(frame);
    frameLayout->addWidget(m_categories);
    frameLayout->addWidget(m_stack, 1);
    outer->addWidget(frame, 1);

    buildEditorPage();
    buildMarkdownPage();
    buildSavePage();
    buildViewPage();
    buildShortcutsPage();
    for (int i = 0; i < m_stack->count(); ++i)
        assignMnemonics(m_stack->widget(i), {});

    auto *buttons = new QHBoxLayout;
    auto *help = textButton(tr("Help"), QStringLiteral("help"), this);
    auto *close = textButton(tr("Close"), QStringLiteral("close"), this);
    close->setDefault(true);
    buttons->addWidget(help);
    buttons->addStretch(1);
    buttons->addWidget(close);
    outer->addLayout(buttons);

    connect(help, &QAbstractButton::clicked, this, [this] {
        QMessageBox::information(this, windowTitle(),
                                 tr("Changes apply as soon as you make them.\n\n"
                                    "To change a keyboard shortcut, open Shortcuts, click the shortcut and "
                                    "press the new keys. Press Backspace to remove it, Escape to cancel."));
    });
    connect(close, &QAbstractButton::clicked, this, &QWidget::close);
    connect(m_categories, &QListWidget::currentRowChanged, m_stack, &QStackedWidget::setCurrentIndex);
    // Style sheets cannot bold a single item, so do it on the item itself.
    connect(m_categories, &QListWidget::currentRowChanged, this, [this](int row) {
        for (int i = 0; i < m_categories->count(); ++i) {
            QFont font = m_categories->item(i)->font();
            font.setBold(i == row);
            m_categories->item(i)->setFont(font);
        }
    });
    connect(&Settings::instance(), &Settings::changed, this, &PreferencesDialog::onSettingChanged);

    m_categories->setCurrentRow(0);

    // Leave room for window decorations and the taskbar; pages can scroll.
    // (Qt places it over the window it was opened from, within the screen.)
    if (const QScreen *screen = this->screen()) {
        const QRect available = screen->availableGeometry();
        resize(qMin(640, available.width()), qMin(520, available.height() - 120));
    } else {
        resize(640, 520);
    }
}

void PreferencesDialog::closeEvent(QCloseEvent *event)
{
    if (s_instance == this)
        s_instance.clear();
    QDialog::closeEvent(event);
}

void PreferencesDialog::showPage(QWidget *parent, const QString &page)
{
    if (!s_instance)
        s_instance = new PreferencesDialog(parent);
    s_instance->selectCategory(page);
    s_instance->show();
    s_instance->raise();
    s_instance->activateWindow();
}

void PreferencesDialog::selectCategory(const QString &page)
{
    const int index = m_pageIds.indexOf(page);
    if (index >= 0)
        m_categories->setCurrentRow(index);
}

void PreferencesDialog::onSettingChanged(const QString &changedKey)
{
    const auto refreshers = m_refreshers.values(changedKey);
    for (const auto &refresh : refreshers)
        refresh();
    if (!m_batchingShortcuts && changedKey.startsWith(QLatin1String(key::shortcutsGroup)))
        refreshShortcuts();
}

void PreferencesDialog::track(const char *key, std::function<void()> refresh)
{
    refresh();
    m_refreshers.insert(QString::fromLatin1(key), std::move(refresh));
}

// Page building ------------------------------------------------------------

void PreferencesDialog::beginPage()
{
    m_pageWidget = new QWidget;
    m_pageWidget->setObjectName(QStringLiteral("PrefPage"));
    m_page = new QVBoxLayout(m_pageWidget);
    m_page->setContentsMargins(14, 4, 14, 12);
    m_page->setSpacing(2);
    m_firstHeading = true;
}

void PreferencesDialog::endPage(const QString &category, const QString &pageId)
{
    m_page->addStretch(1);
    auto *scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("PrefScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(m_pageWidget);
    touch::enableKineticScrolling(scroll);
    m_stack->addWidget(scroll);
    m_categories->addItem(category);
    m_pageIds.append(pageId);
    m_page = nullptr;
    m_pageWidget = nullptr;
}

void PreferencesDialog::addHeading(const QString &text)
{
    if (!m_firstHeading)
        m_page->addSpacing(10);
    m_firstHeading = false;
    m_page->addWidget(pref::heading(text));
}

QWidget *PreferencesDialog::addRow(const QString &label, QWidget *control)
{
    QWidget *row = pref::row(label, control);
    m_page->addWidget(row);
    return row;
}

void PreferencesDialog::addReset(QWidget *row, QWidget *control, const char *settingKey, const char *secondKey,
                                 const QString &name, const QString &confirm)
{
    QToolButton *button = pref::addResetButton(row, name.isEmpty() ? QString::fromLatin1(settingKey) + QStringLiteral("Reset") : name);
    connect(button, &QToolButton::clicked, this, [this, settingKey, secondKey, confirm] {
        if (!confirm.isEmpty()
            && QMessageBox::question(this, windowTitle(), confirm, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
                   != QMessageBox::Yes)
            return;
        const Settings::ChangeBatch batch;
        Settings::instance().reset(settingKey);
        if (secondKey)
            Settings::instance().reset(secondKey);
    });
    const auto refresh = [button, control, settingKey, secondKey] {
        const Settings &settings = Settings::instance();
        const QVariant def = settings.defaultValue(settingKey);
        button->setVisible(settings.value(settingKey) != def ||
                           (secondKey && settings.value(secondKey) != settings.defaultValue(secondKey)));
        QString shown = def.toString().isEmpty() ? tr("empty") : def.toString();
        if (auto *combo = qobject_cast<QComboBox *>(control)) {
            const int index = combo->findData(def);
            if (index >= 0)
                shown = combo->itemText(index);
        } else if (auto *spin = qobject_cast<QSpinBox *>(control)) {
            shown = def.toInt() == spin->minimum() && !spin->specialValueText().isEmpty()
                        ? spin->specialValueText() : spin->prefix() + def.toString() + spin->suffix();
        } else if (qobject_cast<QAbstractButton *>(control)) {
            shown = def.toBool() ? tr("On") : tr("Off");
        } else if (secondKey) {
            shown = control->property("defaultFontText").toString();
        }
        button->setToolTip(tr("Reset to default (%1)").arg(shown));
    };
    track(settingKey, refresh);
    if (secondKey)
        m_refreshers.insert(QString::fromLatin1(secondKey), refresh);
}

void PreferencesDialog::addInfo(QWidget *row, const QString &text)
{
    pref::addInfo(row, text);
}

void PreferencesDialog::addSwitch(const QString &label, const char *settingKey)
{
    auto *toggle = new Switch;
    toggle->setObjectName(QString::fromLatin1(settingKey));
    addReset(addRow(label, toggle), toggle, settingKey);
    connect(toggle, &QAbstractButton::toggled, this,
            [settingKey](bool on) { Settings::instance().setValue(settingKey, on); });
    track(settingKey, [toggle, settingKey] {
        const QSignalBlocker blocker(toggle);
        toggle->setChecked(Settings::instance().flag(settingKey));
    });
}

QWidget *PreferencesDialog::addCombo(const QString &label, const char *settingKey, const QList<ComboItem> &items)
{
    auto *combo = pref::comboBox(140);
    combo->setObjectName(QString::fromLatin1(settingKey));
    for (const ComboItem &item : items)
        combo->addItem(item.text, item.value);
    QWidget *row = addRow(label, combo);
    addReset(row, combo, settingKey);
    connect(combo, &QComboBox::currentIndexChanged, this, [combo, settingKey](int index) {
        if (index >= 0)
            Settings::instance().setValue(settingKey, combo->itemData(index));
    });
    track(settingKey, [combo, settingKey] {
        const QSignalBlocker blocker(combo);
        const QVariant value = Settings::instance().value(settingKey);
        int index = combo->findData(value);
        if (index < 0) {
            // A value written by hand or by a newer version: show it rather than hide it.
            const auto numeric = [](const QVariant &v) {
                return v.metaType().id() == QMetaType::Int || v.metaType().id() == QMetaType::Double;
            };
            index = combo->count();
            if (numeric(value) && combo->count() > 0 && numeric(combo->itemData(0))) {
                for (int i = 0; i < combo->count(); ++i) {
                    if (value.toDouble() < combo->itemData(i).toDouble()) {
                        index = i;
                        break;
                    }
                }
            }
            combo->insertItem(index, value.toString(), value);
        }
        combo->setCurrentIndex(index);
    });
    return row;
}

void PreferencesDialog::addTextInput(const QString &label, const char *settingKey, const QString &placeholder)
{
    auto *edit = new QLineEdit;
    edit->setObjectName(QString::fromLatin1(settingKey));
    edit->setPlaceholderText(placeholder);
    edit->setFixedHeight(26);
    edit->setMinimumWidth(200);
    addReset(addRow(label, edit), edit, settingKey);
    connect(edit, &QLineEdit::editingFinished, this,
            [edit, settingKey] { Settings::instance().setValue(settingKey, edit->text()); });
    track(settingKey, [edit, settingKey] {
        const QString text = Settings::instance().text(settingKey);
        if (edit->text() != text)
            edit->setText(text);
    });
}

void PreferencesDialog::buildEditorPage()
{
    beginPage();
    addHeading(tr("Code font"));
    addFontRow(tr("Code font"), QStringLiteral("font"), key::fontFamily, key::fontSize, &theme::editorFont, true);
    addHeading(tr("Display"));
    addSwitch(tr("Display line numbers"), key::lineNumbers);
    addSwitch(tr("Highlight the current line"), key::highlightCurrentLine);
    addSwitch(tr("Draw whitespace"), key::drawWhitespace);
    addCombo(tr("Line spacing"), key::lineSpacing,
             {{QStringLiteral("1.0"), 1.0},
              {QStringLiteral("1.2"), 1.2},
              {QStringLiteral("1.35"), 1.35},
              {QStringLiteral("1.5"), 1.5},
              {QStringLiteral("1.6"), 1.6},
              {QStringLiteral("1.8"), 1.8},
              {QStringLiteral("2.0"), 2.0}});
    addHeading(tr("Indentation"));
    addTabWidthRow();
    addSwitch(tr("Use spaces instead of tabs"), key::insertSpaces);
    addSwitch(tr("Detect indentation from file content"), key::detectIndentation);
    addHeading(tr("Word wrap"));
    addSwitch(tr("Word wrap"), key::wordWrap);
    addHeading(tr("Typing"));
    addSwitch(tr("Auto-close brackets and quotes"), key::autoClose);
    addSwitch(tr("Surround selections when typing a bracket or quote"), key::autoSurround);
    addHeading(tr("Cursors"));
    addCombo(tr("Add a cursor with"), key::multiCursorModifier,
             {{tr("Alt+Click"), QStringLiteral("alt")}, {tr("Ctrl+Click"), QStringLiteral("ctrl")}});
    endPage(tr("Editor"), QStringLiteral("editor"));
}

void PreferencesDialog::addFontRow(const QString &label, const QString &name, const char *familyKey,
                                   const char *sizeKey, QFont (*currentFont)(), bool monospaced)
{
    auto *box = new QWidget;
    auto *layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    auto *input = new ClickableLineEdit;
    input->setObjectName(name);
    input->setReadOnly(true);
    input->setFixedHeight(26);
    input->setMinimumWidth(180);
    input->setCursor(Qt::PointingHandCursor);
    input->onClicked = [this, familyKey, sizeKey, currentFont, monospaced] {
        chooseFont(familyKey, sizeKey, currentFont, monospaced);
    };
    const QFont defaultFont = monospaced ? theme::defaultEditorFont() : theme::defaultTextFont();
    input->setProperty("defaultFontText", QStringLiteral("%1 %2").arg(QFontInfo(defaultFont).family()).arg(qRound(defaultFont.pointSizeF())));
    layout->addWidget(input);
    addReset(addRow(label, box), input, familyKey, sizeKey, name + QStringLiteral("Reset"));

    auto refresh = [input, familyKey, currentFont] {
        const QFont font = currentFont();
        const QString family = Settings::instance().text(familyKey);
        const QString shown = family.isEmpty() ? QFontInfo(font).family() : family;
        input->setText(QStringLiteral("%1 %2").arg(shown).arg(qRound(font.pointSizeF())));
    };
    track(familyKey, refresh);
    m_refreshers.insert(QString::fromLatin1(sizeKey), refresh);
}

// Proportional fonts are allowed unless `monospaced`.
void PreferencesDialog::chooseFont(const char *familyKey, const char *sizeKey, QFont (*currentFont)(),
                                   bool monospaced)
{
    auto *picker = new QFontDialog(currentFont(), this);
    picker->setObjectName(QStringLiteral("fontDialog"));
    picker->setOption(QFontDialog::MonospacedFonts, monospaced);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker, &QFontDialog::fontSelected, this, [familyKey, sizeKey, currentFont](const QFont &font) {
        // Only what was changed: OK on the default keeps the default (its
        // fallback families for other scripts, its size). Qt's dialog lists
        // whole sizes, so one showing the current size rounded (10 for the
        // default 10.35) has not changed it.
        const QFont current = currentFont();
        const qreal size = font.pointSizeF();
        const bool sameSize = qFuzzyCompare(size, current.pointSizeF()) || size == qRound(current.pointSizeF());
        const Settings::ChangeBatch batch; // one re-layout for family and size together
        if (font.family() != QFontInfo(current).family())
            Settings::instance().setValue(familyKey, font.family());
        if (!sameSize)
            Settings::instance().setValue(sizeKey, size);
    });
    picker->open();
}

void PreferencesDialog::addTabWidthRow()
{
    auto *box = new QWidget;
    box->setObjectName(QString::fromLatin1(key::tabWidth));
    auto *layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    auto *minus = smallButton(QStringLiteral("−"), QStringLiteral("minus"));
    auto *plus = smallButton(QStringLiteral("+"), QStringLiteral("plus"));
    auto *value = new QLabel;
    value->setObjectName(QStringLiteral("value"));
    value->setAlignment(Qt::AlignCenter);
    value->setFixedWidth(32);
    layout->addWidget(minus);
    layout->addWidget(value);
    layout->addWidget(plus);
    addReset(addRow(tr("Tab width"), box), box, key::tabWidth);

    auto step = [](int delta) {
        const int width = std::clamp(Settings::instance().number(key::tabWidth) + delta, 1, 16);
        Settings::instance().setValue(key::tabWidth, width);
    };
    connect(minus, &QAbstractButton::clicked, this, [step] { step(-1); });
    connect(plus, &QAbstractButton::clicked, this, [step] { step(1); });
    track(key::tabWidth, [value] { value->setText(QString::number(Settings::instance().number(key::tabWidth))); });
}

void PreferencesDialog::buildMarkdownPage()
{
    beginPage();
    addHeading(tr("Editing"));
    addCombo(tr("Default mode"), key::defaultMode,
             {{tr("Source"), QStringLiteral("source")},
              {tr("Source / Visual"), QStringLiteral("split")},
              {tr("Visual Editor"), QStringLiteral("visual")},
              {tr("View Only"), QStringLiteral("view")}});
    addSwitch(tr("Highlight the block being edited"), key::highlightActiveBlock);
    // Which line stays level in both halves of Source / Visual when one scrolls.
    addCombo(tr("Line up Source and Visual at"), key::syncAnchor,
             {{tr("Top of the view"), QStringLiteral("top")}, {tr("Middle of the view"), QStringLiteral("middle")}});
    // Tables, figures, equations and code blocks, when a document opens.
    addCombo(tr("Blocks start"), key::blocksStartCollapsed,
             {{tr("Expanded"), false}, {tr("Collapsed"), true}});
    addReadModeRows();
    addHeading(tr("Rendering"));
    addSwitch(tr("Treat single line breaks as line breaks"), key::breaks);
    addSwitch(tr("Turn URL-like text into links"), key::linkify);
    addSwitch(tr("Smart quotes and dashes"), key::typographer);
    addFontRow(tr("Text font"), QStringLiteral("textFont"), key::textFontFamily, key::textFontSize, &theme::textFont,
               false);
    addCombo(tr("Line spacing"), key::textLineHeight,
             {{QStringLiteral("1.0"), 1.0},
              {QStringLiteral("1.2"), 1.2},
              {QStringLiteral("1.35"), 1.35},
              {QStringLiteral("1.5"), 1.5},
              {QStringLiteral("1.6"), 1.6},
              {QStringLiteral("1.8"), 1.8},
              {QStringLiteral("2.0"), 2.0}});
    // Both edges straight, long words divided: where lines are short, or anywhere.
    addCombo(tr("Justify text"), key::justifyText,
             {{tr("Off"), QStringLiteral("off")},
              {tr("In columns"), QStringLiteral("columns")},
              {tr("Everywhere"), QStringLiteral("everywhere")}});
    addCombo(tr("Front matter"), key::frontMatter,
             {{tr("Hide"), QStringLiteral("hide")},
              {tr("Code block"), QStringLiteral("code")},
              {tr("Table"), QStringLiteral("table")}});
    addHeading(tr("Images"));
    // (Any one group: a right click on it.)
    addCombo(tr("Pictures together"), key::picturesTogether,
             {{tr("Side by Side"), QStringLiteral("side")},
              {tr("One Large, the Rest Small"), QStringLiteral("large")},
              {tr("Equal Tiles"), QStringLiteral("tiles")},
              {tr("One Below the Other"), QStringLiteral("below")}});
    addSwitch(tr("Enlarge pictures when pointing at them"), key::enlargePictures);
    addPictureCacheRow();
    addHeading(tr("Math"));
    addSwitch(tr("Render math"), key::renderMath);
    {
        auto *toggle = new Switch;
        toggle->setObjectName(QString::fromLatin1(key::mathWithoutSandbox));
        const QString warning = tr("When on, formulas from untrusted documents could reach your files if the sandbox is unavailable.");
        toggle->setToolTip(warning);
        QWidget *row = addRow(tr("Draw formulas when the sandbox is unavailable"), toggle);
        addReset(row, toggle, key::mathWithoutSandbox);
        addInfo(row, warning);
        connect(toggle, &QAbstractButton::toggled, this,
                [](bool on) { Settings::instance().setValue(key::mathWithoutSandbox, on); });
        track(key::mathWithoutSandbox, [toggle] {
            const QSignalBlocker blocker(toggle);
            toggle->setChecked(Settings::instance().flag(key::mathWithoutSandbox));
        });
    }
    addMacroTable();
    addHeading(tr("Diagrams"));
    addCombo(tr("Mermaid theme"), key::mermaidTheme,
             {{tr("Match app"), QStringLiteral("auto")},
              {tr("Base"), QStringLiteral("base")},
              {tr("Default"), QStringLiteral("default")},
              {tr("Forest"), QStringLiteral("forest")},
              {tr("Neutral"), QStringLiteral("neutral")},
              {tr("Dark"), QStringLiteral("dark")}});
    addDiagramTextRow();
    addHeading(tr("Images"));
    addCombo(tr("Remote images"), key::remoteImages,
             {{tr("Ask before loading"), QStringLiteral("ask")}, {tr("Never load"), QStringLiteral("never")}});
    addCombo(tr("Images in rarely used formats"), key::rareImages,
             {{tr("Ask before loading"), QStringLiteral("ask")}, {tr("Always load"), QStringLiteral("always")},
              {tr("Never load"), QStringLiteral("never")}});
    addHeading(tr("Links and paste"));
    addTextInput(tr("Folder for pasted images"), key::pasteImageFolder, tr("e.g. images/"));
    addSwitch(tr("Update links when pasting Markdown"), key::updateLinksOnPaste);
    addSwitch(tr("Check links for errors"), key::validateLinks);
    endPage(tr("Markdown"), QStringLiteral("markdown"));
}

// How big the text in diagrams is: points, as body text of that size, or the
// diagram theme's own. A diagram can set its own size, which wins.
void PreferencesDialog::addDiagramTextRow()
{
    auto *size = new QSpinBox;
    size->setObjectName(QString::fromLatin1(key::diagramFontSize));
    size->setRange(0, 40);
    size->setSpecialValueText(tr("Automatic"));
    size->setSuffix(tr(" pt"));
    size->setKeyboardTracking(false); // one change when typing is done, not one per digit
    size->setFixedHeight(26);
    size->setMinimumWidth(110);
    QWidget *row = addRow(tr("Diagram text size"), size);
    addReset(row, size, key::diagramFontSize);
    addInfo(row, tr("A diagram can set its own size with a %%{init: {'themeVariables': {'fontSize': '18px'}}}%% line."));
    connect(size, &QSpinBox::valueChanged, this,
            [](int points) { Settings::instance().setValue(key::diagramFontSize, points); });
    track(key::diagramFontSize, [size] {
        const QSignalBlocker blocker(size);
        size->setValue(Settings::instance().number(key::diagramFontSize));
    });
}

// Where a tab in read mode (Visual mode, locked) starts; the bar over it
// changes that tab only.
void PreferencesDialog::addReadModeRows()
{
    addHeading(tr("Read mode"));
    // Only for a tab opened in View Only; the status bar's Scroll and Columns change one tab.
    addCombo(tr("Start in"), key::readStart,
             {{tr("Scroll"), QStringLiteral("scroll")}, {tr("Columns"), QStringLiteral("columns")}});
    // The unit is in the label, as for "Characters per column", so the box shows a plain number.
    auto *scrollChars = new ScrollCharsSpin;
    scrollChars->setObjectName(QString::fromLatin1(key::scrollChars));
    scrollChars->setSpecialValueText(tr("Full window"));
    scrollChars->setKeyboardTracking(false);
    scrollChars->setFixedHeight(26);
    scrollChars->setMinimumWidth(110);
    // (View Only in Scroll; "Full window" is the whole width. Columns are not affected.)
    addReset(addRow(tr("Characters per line in Scroll"), scrollChars), scrollChars, key::scrollChars);
    connect(scrollChars, &QSpinBox::valueChanged, this, [scrollChars](int chars) {
        // 0, or in steps of 5 within the range.
        const int stepped = chars <= 0 ? 0
                                       : qBound(ScrollCharsSpin::least, qRound(chars / 5.0) * 5, ScrollCharsSpin::most);
        Settings::instance().setValue(key::scrollChars, stepped);
        if (stepped != chars) {
            const QSignalBlocker blocker(scrollChars);
            scrollChars->setValue(stepped);
        }
    });
    track(key::scrollChars, [scrollChars] {
        const QSignalBlocker blocker(scrollChars);
        scrollChars->setValue(Settings::instance().number(key::scrollChars));
    });
    // As many as fit (0) or a count. No fixed top: a count wider than the window
    // allows gets what fits, so a very wide screen can use many.
    auto *columns = new QSpinBox;
    columns->setObjectName(QString::fromLatin1(key::readColumns));
    columns->setRange(0, 99);
    columns->setSpecialValueText(tr("As many as fit"));
    columns->setKeyboardTracking(false);
    columns->setFixedHeight(26);
    columns->setMinimumWidth(110);
    QWidget *columnsRow = addRow(tr("Columns"), columns);
    addReset(columnsRow, columns, key::readColumns);
    addInfo(columnsRow, tr("With \u201cAs many as fit\u201d, a new tab starts with as many columns as fit at the window's width, font size and zoom. After that, the count stays until you change it."));
    connect(columns, &QSpinBox::valueChanged, this,
            [](int count) { Settings::instance().setValue(key::readColumns, count); });
    track(key::readColumns, [columns] {
        const QSignalBlocker blocker(columns);
        columns->setValue(Settings::instance().number(key::readColumns));
    });
    auto *spin = new QSpinBox;
    spin->setObjectName(QString::fromLatin1(key::readChars));
    spin->setRange(columns::minChars, columns::maxChars);
    spin->setSingleStep(5);
    spin->setKeyboardTracking(false); // one change when typing is done, not one per digit
    spin->setFixedHeight(26);
    spin->setMinimumWidth(110);
    addReset(addRow(tr("Characters per column"), spin), spin, key::readChars);
    connect(spin, &QSpinBox::valueChanged, this, [spin](int chars) {
        // In steps of 5, as the bar's slider has them.
        const int stepped = qBound(columns::minChars, qRound(chars / 5.0) * 5, columns::maxChars);
        Settings::instance().setValue(key::readChars, stepped);
        if (stepped != chars) {
            const QSignalBlocker blocker(spin);
            spin->setValue(stepped);
        }
    });
    track(key::readChars, [spin] {
        const QSignalBlocker blocker(spin);
        spin->setValue(Settings::instance().number(key::readChars));
    });

    addCombo(tr("Lines kept from the previous page"), key::readKeptLines,
             {{QStringLiteral("0"), 0}, {QStringLiteral("1"), 1}, {QStringLiteral("2"), 2}, {QStringLiteral("3"), 3},
              {QStringLiteral("4"), 4}, {QStringLiteral("5"), 5}});
    // Where a new tab starts; the Columns popup of the status bar changes one tab.
    QList<ComboItem> moves;
    for (const DocumentTab::CaretMoveChoice &choice : DocumentTab::caretMoveChoices())
        moves.append({choice.text, choice.key});
    addCombo(tr("When typing passes the last column"), key::caretMove, moves);
}

void PreferencesDialog::addPictureCacheRow()
{
    const QString hint = tr("Memory used to keep decoded pictures so scrolling and resizing stay fast. Larger is "
                            "faster on pages with many big images; pictures are only kept while the document is "
                            "open. Default %1 MiB.")
                             .arg(pictureCacheDefaultMiB);
    auto *spin = new QSpinBox;
    spin->setObjectName(QString::fromLatin1(key::pictureCacheMiB));
    spin->setRange(pictureCacheMinMiB, pictureCacheMaxMiB);
    spin->setSuffix(tr(" MiB"));
    spin->setSingleStep(16);
    spin->setKeyboardTracking(false); // one change when typing is done, not one per digit
    spin->setFixedHeight(26);
    spin->setMinimumWidth(110);
    QWidget *row = addRow(tr("Picture cache size"), spin);
    addReset(row, spin, key::pictureCacheMiB);
    addInfo(row, hint);
    connect(spin, &QSpinBox::valueChanged, this,
            [](int mib) { Settings::instance().setValue(key::pictureCacheMiB, mib); });
    track(key::pictureCacheMiB, [spin] {
        const QSignalBlocker blocker(spin);
        spin->setValue(Settings::instance().number(key::pictureCacheMiB));
    });
}

void PreferencesDialog::addMacroTable()
{
    // (All of them at once, so it asks first.)
    addReset(addRow(tr("Macros"), nullptr), nullptr, key::mathMacros, nullptr, QStringLiteral("macrosReset"),
             tr("Remove all your math macros?"));

    auto *table = new QWidget;
    table->setObjectName(QStringLiteral("macroTable"));
    auto *tableLayout = new QVBoxLayout(table);
    tableLayout->setContentsMargins(rowIndent, 0, 0, 0);
    tableLayout->setSpacing(4);

    auto *header = new QHBoxLayout;
    header->setSpacing(6);
    auto *command = new QLabel(tr("Command"));
    auto *expands = new QLabel(tr("Expands to"));
    for (QLabel *l : {command, expands})
        l->setObjectName(QStringLiteral("PrefMuted"));
    command->setFixedWidth(150);
    header->addWidget(command);
    header->addWidget(expands, 1);
    header->addSpacing(26);
    tableLayout->addLayout(header);

    m_macroRows = new QVBoxLayout;
    m_macroRows->setSpacing(4);
    tableLayout->addLayout(m_macroRows);

    auto *add = textButton(tr("+ Add macro"), QStringLiteral("addMacro"));
    add->setProperty("link", true);
    add->setFlat(true);
    tableLayout->addWidget(add, 0, Qt::AlignLeft);
    m_page->addWidget(table);

    connect(add, &QAbstractButton::clicked, this, [this] { addMacroRow({}, {}); });
    track(key::mathMacros, [this] {
        const QVariantMap macros = Settings::instance().value(key::mathMacros).toMap();
        // Our own save comes back here; rebuilding would steal focus mid-edit.
        if (macros == collectMacros())
            return;
        while (QLayoutItem *item = m_macroRows->takeAt(0)) {
            if (QWidget *w = item->widget())
                w->deleteLater();
            delete item;
        }
        for (auto it = macros.cbegin(); it != macros.cend(); ++it)
            addMacroRow(it.key(), it.value().toString());
    });
}

void PreferencesDialog::addMacroRow(const QString &command, const QString &expansion)
{
    auto *row = new QWidget;
    row->setObjectName(QStringLiteral("macroRow"));
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto *commandEdit = new QLineEdit(command);
    commandEdit->setObjectName(QStringLiteral("macroCommand"));
    commandEdit->setFixedSize(150, 26);
    auto *expansionEdit = new QLineEdit(expansion);
    expansionEdit->setObjectName(QStringLiteral("macroExpansion"));
    expansionEdit->setFixedHeight(26);
    for (QLineEdit *edit : {commandEdit, expansionEdit}) {
        edit->setFont(theme::editorFont());
        connect(edit, &QLineEdit::editingFinished, this, [this] { saveMacros(); });
    }
    auto *remove = smallButton(QStringLiteral("✕"), QStringLiteral("macroRemove"));
    layout->addWidget(commandEdit);
    layout->addWidget(expansionEdit, 1);
    layout->addWidget(remove);
    m_macroRows->addWidget(row);

    connect(remove, &QAbstractButton::clicked, this, [this, row] {
        m_macroRows->removeWidget(row);
        row->hide();
        row->deleteLater();
        saveMacros();
    });
    if (command.isEmpty() && expansion.isEmpty())
        commandEdit->setFocus();
}

QVariantMap PreferencesDialog::collectMacros() const
{
    QVariantMap macros;
    for (int i = 0; i < m_macroRows->count(); ++i) {
        const QWidget *row = m_macroRows->itemAt(i)->widget();
        if (!row)
            continue;
        const QString command = row->findChild<QLineEdit *>(QStringLiteral("macroCommand"))->text().trimmed();
        if (!command.isEmpty())
            macros.insert(command, row->findChild<QLineEdit *>(QStringLiteral("macroExpansion"))->text());
    }
    return macros;
}

void PreferencesDialog::saveMacros()
{
    Settings::instance().setValue(key::mathMacros, collectMacros());
}

void PreferencesDialog::buildSavePage()
{
    beginPage();
    addHeading(tr("Restore"));
    addSwitch(tr("Recover unsaved changes after a crash or forced shutdown"), key::restoreUnsaved);
    addSwitch(tr("Reopen last session's files"), key::restoreSession);
    addSwitch(tr("Remember recently opened files"), key::rememberRecent);
    addHeading(tr("Auto save"));
    addCombo(tr("Auto save"), key::autoSave,
             {{tr("Off"), QStringLiteral("off")},
              {tr("After a delay"), QStringLiteral("afterDelay")},
              {tr("When focus changes"), QStringLiteral("onFocusChange")}});
    addHeading(tr("Opening files"));
    addSwitch(tr("Guess the encoding of files that aren't UTF-8"), key::guessEncoding);
    addLegacyEncodingRow();
    addHeading(tr("New files"));
    addCombo(tr("Open new files as"), key::newFileLanguage,
             {{tr("Markdown"), QStringLiteral("markdown")}, {tr("Plain text"), QStringLiteral("plaintext")}});
    addCombo(tr("Encoding"), key::encoding,
             {{tr("UTF-8"), QStringLiteral("utf8")},
              {tr("UTF-8 with BOM"), QStringLiteral("utf8bom")},
              {tr("UTF-16 LE"), QStringLiteral("utf16le")}});
    addCombo(tr("Line endings"), key::lineEnding,
             {{tr("System default"), QStringLiteral("auto")},
              {tr("Unix (LF)"), QStringLiteral("lf")},
              {tr("Windows (CRLF)"), QStringLiteral("crlf")}});
    endPage(tr("Save"), QStringLiteral("save"));
}

void PreferencesDialog::addLegacyEncodingRow()
{
    QList<ComboItem> items{{tr("Automatic (system)"), QString()}};
    // Unicode encodings (the first group) are not "legacy".
    const auto groups = encoding::curatedGroups();
    for (qsizetype i = 1; i < groups.size(); ++i) {
        for (const encoding::Entry &entry : groups[i])
            items.append({entry.label, entry.name});
    }
    addCombo(tr("Encoding for non-UTF-8 files"), key::legacyEncoding, items);
}

// "Colors" row: how many colours differ from the theme, and the dialog button.
void PreferencesDialog::addColorsRow()
{
    auto *box = new QWidget;
    auto *boxLayout = new QHBoxLayout(box);
    boxLayout->setContentsMargins(0, 0, 0, 0);
    boxLayout->setSpacing(12);
    auto *summary = new QLabel;
    summary->setObjectName(QStringLiteral("PrefMuted"));
    auto *customize = textButton(tr("Customize colors…"), QStringLiteral("customizeColors"), box);
    boxLayout->addWidget(summary);
    boxLayout->addWidget(customize);
    // (Room where other rows have their reset button, to line up with them.)
    QWidget *row = addRow(tr("Colors"), box);
    pref::addResetButton(row, QStringLiteral("colorsResetRoom"));

    const auto refresh = [summary] {
        const QString id = theme::currentThemeId();
        const int changed = int(Settings::instance().overriddenColors(id).size());
        summary->setText(changed > 0 ? tr("%1 changed from %2").arg(changed).arg(theme::themeLabel(id)) : QString());
    };
    refresh();
    connect(&Settings::instance(), &Settings::changed, summary, [refresh](const QString &changedKey) {
        if (changedKey == QLatin1String(key::theme) || changedKey.startsWith(QLatin1String(key::colorsGroup)))
            refresh();
    });
    connect(customize, &QAbstractButton::clicked, this, [this] {
        CustomizeColorsDialog dialog(this);
        dialog.exec();
    });
}

void PreferencesDialog::buildViewPage()
{
    beginPage();
    addHeading(tr("Appearance"));
    QList<ComboItem> themes;
    for (const theme::ThemeInfo &info : theme::themes())
        themes.append({info.label, info.id});
    addCombo(tr("Theme"), key::theme, themes);
    addColorsRow();
    addHeading(tr("Layout"));
    addSwitch(tr("Show status bar"), key::statusBar);
    addSwitch(tr("Show Outline panel for Markdown files"), key::outline);
    addCombo(tr("Default zoom level"), key::zoom, {{QStringLiteral("90%"), 90}, {QStringLiteral("100%"), 100},
                                                   {QStringLiteral("110%"), 110}, {QStringLiteral("125%"), 125}});
    addHeading(tr("Windows"));
    addCombo(tr("When the last tab is closed"), key::lastTabClosed,
             {{tr("Keep the window open"), QStringLiteral("keep")}, {tr("Close the window"), QStringLiteral("close")}});
    addCombo(tr("Open files from the file manager in"), key::externalFilesWindow,
             {{tr("The last active window"), QStringLiteral("active")}, {tr("A new window"), QStringLiteral("new")}});
    QWidget *figures = addCombo(tr("Clicking a figure opens"), key::figureClick,
                                {{tr("Floating view"), QStringLiteral("float")},
                                 {tr("Tab"), QStringLiteral("tab")},
                                 {tr("New window"), QStringLiteral("window")}});
    addInfo(figures, tr("For pictures, diagrams, tables and equations in the Visual view. The floating view shows "
                        "the figure over the window, with buttons to open it as a tab or in a new window. A figure "
                        "already open in a tab or window is shown there instead."));
    endPage(tr("View"), QStringLiteral("view"));
}

void PreferencesDialog::buildShortcutsPage()
{
    beginPage();

    auto *titleRow = new QWidget;
    auto *titleLayout = new QHBoxLayout(titleRow);
    titleLayout->setContentsMargins(0, 6, 0, 4);
    auto *title = new QLabel(tr("Keyboard shortcuts"));
    title->setObjectName(QStringLiteral("PrefHeading"));
    auto *resetAll = textButton(tr("Reset All"), QStringLiteral("resetAllShortcuts"));
    titleLayout->addWidget(title, 1);
    titleLayout->addWidget(resetAll);
    m_page->addWidget(titleRow);
    connect(resetAll, &QAbstractButton::clicked, this, [this] {
        // One change is announced per shortcut: refresh the table once after
        // the last, not after each.
        m_batchingShortcuts = true;
        Settings::instance().resetAllShortcuts();
        m_batchingShortcuts = false;
        refreshShortcuts();
    });

    for (const QString &category : registryCategories()) {
        auto *heading = new QLabel(category);
        heading->setObjectName(QStringLiteral("PrefHeading"));
        m_page->addSpacing(8);
        m_page->addWidget(heading);

        for (const Command &command : commands()) {
            if (command.category != category)
                continue;
            auto *row = new QWidget;
            row->setObjectName(QStringLiteral("shortcut-row-") + command.id);
            auto *rowLayout = new QVBoxLayout(row);
            rowLayout->setContentsMargins(rowIndent, 2, 0, 2);
            rowLayout->setSpacing(2);

            auto *line = new QHBoxLayout;
            line->setSpacing(8);
            auto *label = new QLabel(command.text);
            auto *cell = new ShortcutCell(row);
            cell->setObjectName(QStringLiteral("shortcut-") + command.id);
            cell->setFixedSize(150, 24);
            auto *reset = smallButton(QStringLiteral("↺"), QStringLiteral("shortcut-reset-") + command.id, row);
            reset->setToolTip(tr("Restore the default shortcut"));
            auto policy = reset->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            reset->setSizePolicy(policy);
            reset->setFixedSize(24, 24);
            line->addWidget(label, 1);
            line->addWidget(cell);
            line->addWidget(reset);
            rowLayout->addLayout(line);

            auto *warning = new QLabel;
            warning->setObjectName(QStringLiteral("shortcut-warning-") + command.id);
            warning->setProperty("warning", true);
            warning->setWordWrap(true);
            warning->hide();
            auto *resolve = new QPushButton(tr("Remove from other"), row);
            resolve->setObjectName(QStringLiteral("shortcut-resolve-") + command.id);
            resolve->setProperty("link", true);
            resolve->setFlat(true);
            resolve->setCursor(Qt::PointingHandCursor);
            resolve->hide();
            auto *warningLine = new QHBoxLayout;
            warningLine->setSpacing(8);
            warningLine->addWidget(warning, 1);
            warningLine->addWidget(resolve, 0, Qt::AlignTop);
            rowLayout->addLayout(warningLine);
            m_page->addWidget(row);

            const QString id = command.id;
            cell->onAssign = [id](const QList<QKeySequence> &keys) {
                Settings::instance().setShortcutOverride(id, keys);
            };
            connect(reset, &QAbstractButton::clicked, this, [id] { Settings::instance().resetShortcut(id); });
            connect(resolve, &QAbstractButton::clicked, this, [id] { removeConflictingShortcuts(id); });
            m_shortcutRows.append({id, cell, reset, warning, resolve});
        }
    }
    endPage(tr("Shortcuts"), QStringLiteral("shortcuts"));
    refreshShortcuts();
}

void PreferencesDialog::refreshShortcuts()
{
    const Settings &settings = Settings::instance();
    // Each command's effective keys, read from the settings once; the
    // conflict search below is then pure in-memory work.
    struct Binding
    {
        QString id;
        QList<QKeySequence> keys;
    };
    QList<Binding> bindings;
    QHash<QString, QList<QKeySequence>> keysById;
    for (const Command &c : commands()) {
        const QList<QKeySequence> keys = shortcutsFor(c.id);
        keysById.insert(c.id, keys);
        if (!keys.isEmpty())
            bindings.append({c.id, keys});
    }
    for (const ShortcutRow &row : std::as_const(m_shortcutRows)) {
        const QList<QKeySequence> keys = keysById.value(row.id);
        QStringList names;
        for (const QKeySequence &sequence : keys)
            names.append(sequence.toString(QKeySequence::NativeText));
        QStringList others;
        bool identical = false;
        bool prefix = false;
        for (const Binding &binding : std::as_const(bindings)) {
            if (binding.id == row.id)
                continue;
            for (const QKeySequence &mine : keys) {
                for (const QKeySequence &theirs : binding.keys) {
                    if (!shortcutsClash(mine, theirs))
                        continue;
                    if (const Command *other = command(binding.id))
                        others.append(QStringLiteral("%1 (%2)").arg(other->text, theirs.toString(QKeySequence::NativeText)));
                    (mine == theirs ? identical : prefix) = true;
                }
            }
        }
        const bool commandConflict = !others.isEmpty();
        bool menu = false;
        for (const QKeySequence &sequence : keys) {
            const QString title = menuForMnemonic(sequence);
            if (!title.isEmpty()) {
                others.append(tr("the %1 menu (%2)").arg(title, sequence.toString(QKeySequence::NativeText)));
                menu = true;
            }
        }
        others.removeDuplicates();
        const bool modified = settings.hasShortcutOverride(row.id);
        row.cell->setShortcut(names.join(QStringLiteral(", ")), modified);
        row.reset->setVisible(modified);
        // What Qt does (see shortcutsClash() in Commands.cpp): identical keys trigger
        // nothing; a key that starts another's chord wins, so the chord can't
        // be completed.
        QStringList consequences;
        if (identical)
            consequences.append(tr("Neither shortcut will work while the conflict remains."));
        if (prefix)
            consequences.append(tr("The two-key shortcut can't be completed while the conflict remains."));
        if (menu)
            consequences.append(tr("The command won't run; the key opens the menu instead."));
        row.warning->setText(others.isEmpty() ? QString()
                                              : tr("Conflicts with: %1.").arg(others.join(QStringLiteral(", "))) + u' '
                                                    + consequences.join(u' '));
        row.warning->setVisible(!others.isEmpty());
        row.resolve->setVisible(commandConflict); // A menu can't be unbound.
    }
}

} // namespace vn
