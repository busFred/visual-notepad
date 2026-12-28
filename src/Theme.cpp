#include "Theme.h"

#include "DesktopSettings.h"
#include "Settings.h"

#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/Theme>

#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGroupBox>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPalette>
#include <QProxyStyle>
#include <QScreen>
#include <QStyleFactory>
#include <QTabBar>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cmath>

namespace vn::theme {

namespace {

QString hex(const QColor &c)
{
    return c.name(QColor::HexRgb);
}

struct RoleInfo
{
    const char *name;
    QRgb standard;
    QRgb classic;
    QRgb modern;
};

// Indexed by Role. Standard and Classic are Windows' two classic schemes:
// button faces #D4D0C8 and #C0C0C0, highlights #0A246A and #000080; the
// panels around them are the same steps lighter or darker from the face (a
// warm grey for Standard, a neutral one for Classic). Modern follows Windows
// 11 Notepad.
constexpr RoleInfo roleTable[] = {
    {"menuBar", 0xD4D0C8, 0xC0C0C0, 0xF3F3F3},
    {"menu", 0xD4D0C8, 0xC0C0C0, 0xF9F9F9},
    {"menuHover", 0x0A246A, 0x000080, 0xE5E5E5},
    {"menuHoverText", 0xFFFFFF, 0xFFFFFF, 0x1A1A1A},
    {"tabStrip", 0xD4D0C8, 0xC0C0C0, 0xF3F3F3},
    {"statusBar", 0xD4D0C8, 0xC0C0C0, 0xF3F3F3},
    {"activeTab", 0xFFFFFF, 0xFFFFFF, 0xFFFFFF},
    {"inactiveTab", 0xDDDAD4, 0xCCCCCC, 0xF3F3F3},
    {"inactiveTabText", 0x555555, 0x404040, 0x5C5C5C},
    {"sideBar", 0xDDDAD4, 0xCCCCCC, 0xF9F9F9},
    {"sideBarHover", 0xD3D0C9, 0xC4C4C4, 0xEAEAEA},
    {"panelTitle", 0xCBC7BD, 0xB4B4B4, 0xE5E5E5},
    {"divider", 0xBAB5AB, 0x999999, 0xE5E5E5},
    {"surface", 0xE9E7E2, 0xDCDCDC, 0xF9F9F9},
    {"button", 0xD4D0C8, 0xC0C0C0, 0xFBFBFB},
    {"buttonHover", 0xE0DDD6, 0xCECECE, 0xF5F5F5},
    {"editor", 0xFFFFFF, 0xFFFFFF, 0xFFFFFF},
    {"text", 0x222222, 0x000000, 0x1A1A1A},
    {"selection", 0x0A246A, 0x000080, 0xCCE4F7},
    {"selectionText", 0xFFFFFF, 0xFFFFFF, 0x1A1A1A},
    {"accent", 0x0A246A, 0x000080, 0x005FB8},
    {"accentBorder", 0x9AA7C4, 0x8080C0, 0x99C3E6},
    {"switchOn", 0x6F82AD, 0x4A5FA8, 0x005FB8},
    {"activeBlock", 0xF6F5F3, 0xF4F4F4, 0xF9F9F9},
    {"currentLine", 0xE9E7E2, 0xEBEBEB, 0xF5F5F5},
    {"codeBlock", 0xE4E2DD, 0xE2E2E2, 0xF3F3F3},
    {"gutterText", 0x9A9488, 0x808080, 0x9A9A9A},
    {"gripDots", 0x8F8A7F, 0x808080, 0x8A8A8A},
    {"mutedText", 0x7C766A, 0x808080, 0x5C5C5C},
};
static_assert(std::size(roleTable) == size_t(Role::Count));

const QList<ThemeInfo> &themeList()
{
    static const QList<ThemeInfo> list = {
        {QStringLiteral("modern"), QCoreApplication::translate("vn::theme", "Windows Modern")},
        {QStringLiteral("standard"), QCoreApplication::translate("vn::theme", "Windows Standard")},
        {QStringLiteral("classic"), QCoreApplication::translate("vn::theme", "Windows Classic")},
    };
    return list;
}

QApplication *s_app = nullptr;
std::array<QColor, size_t(Role::Count)> s_colors;
bool s_colorsBuilt = false;
int s_blockers = 0;
bool s_pending = false;
int s_paper = 0; // PaperColors alive

void rebuildColors()
{
    const QString id = currentThemeId();
    for (int i = 0; i < int(Role::Count); ++i) {
        const QColor override = Settings::instance().colorOverride(id, roleName(Role(i)));
        s_colors[i] = override.isValid() ? override : defaultColor(id, Role(i));
    }
    s_colorsBuilt = true;
}

void onSettingChanged(const QString &changedKey)
{
    if (changedKey != QLatin1String(key::theme) && !changedKey.startsWith(QLatin1String(key::colorsGroup)))
        return;
    if (s_blockers > 0)
        s_pending = true;
    else if (s_app)
        apply(*s_app);
}

// Fusion, with mnemonic underlines only while they're useful, as on Windows
// and in Firefox: while Alt is held, and while the menu bar or a menu is used
// from the keyboard (tapping Alt selects the menu bar).
class AppStyle : public QProxyStyle
{
public:
    AppStyle()
        : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion")))
    {
    }

    void polish(QApplication *app) override
    {
        QProxyStyle::polish(app);
        app->installEventFilter(this);
        // styleHint() runs for every disabled text painted; the theme only
        // changes through the settings, so remember the answer until then.
        m_etchDisabled = -1;
        if (!m_watchingSettings) {
            m_watchingSettings = true;
            connect(&Settings::instance(), &Settings::changed, this, [this](const QString &changedKey) {
                if (changedKey == QLatin1String(key::theme))
                    m_etchDisabled = -1;
            });
        }
    }

    void unpolish(QApplication *app) override
    {
        app->removeEventFilter(this);
        QProxyStyle::unpolish(app);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::KeyPress:
            if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Alt)
                setMnemonicsShown(true);
            break;
        case QEvent::KeyRelease:
            // After QMenuBar has seen the release (a tap selects the bar).
            if (m_mnemonicsShown)
                QTimer::singleShot(0, this, [this] { setMnemonicsShown(keyboardMenuInUse()); });
            break;
        case QEvent::Hide:
            if (m_mnemonicsShown && qobject_cast<QMenu *>(watched))
                QTimer::singleShot(0, this, [this] { setMnemonicsShown(keyboardMenuInUse()); });
            break;
        case QEvent::MouseButtonPress:
        case QEvent::ApplicationDeactivate:
            setMnemonicsShown(false);
            break;
        default:
            break;
        }
        return QProxyStyle::eventFilter(watched, event);
    }

    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *returnData) const override
    {
        if (hint == SH_UnderlineShortcut)
            return m_mnemonicsShown;
        // No icons on dialog buttons, as on Windows.
        if (hint == SH_DialogButtonBox_ButtonsHaveIcons)
            return 0;
        // Windows button order everywhere: Save, Don't Save, Cancel; OK, Cancel.
        if (hint == SH_DialogButtonLayout)
            return QDialogButtonBox::WinLayout;
        // Classic Windows draws disabled text etched (grey with a white
        // shadow), which stays legible on the grey faces.
        if (hint == SH_EtchDisabledText) {
            if (m_etchDisabled < 0)
                m_etchDisabled = currentThemeId() != QLatin1String("modern");
            return m_etchDisabled;
        }
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }

    // Fusion's drawItemText ignores SH_EtchDisabledText, so draw the etch here.
    void drawItemText(QPainter *painter, const QRect &rect, int flags, const QPalette &palette, bool enabled,
                      const QString &text, QPalette::ColorRole textRole) const override
    {
        if (!enabled && styleHint(SH_EtchDisabledText, nullptr, nullptr, nullptr)) {
            painter->save();
            painter->setPen(palette.color(QPalette::Light));
            painter->drawText(rect.translated(1, 1), flags, text);
            painter->restore();
        }
        QProxyStyle::drawItemText(painter, rect, flags, palette, enabled, text, textRole);
    }

    // Fusion's message box icons are pale on a grey dialog; ours have outlines.
    QIcon standardIcon(StandardPixmap icon, const QStyleOption *option, const QWidget *widget) const override
    {
        const char *name = icon == SP_MessageBoxWarning       ? "warning"
                           : icon == SP_MessageBoxCritical    ? "error"
                           : icon == SP_MessageBoxInformation ? "information"
                           : icon == SP_MessageBoxQuestion    ? "question"
                                                              : nullptr;
        if (name)
            return QIcon(QStringLiteral(":/vn/icons/dialog-%1.svg").arg(QLatin1String(name)));
        return QProxyStyle::standardIcon(icon, option, widget);
    }

private:
    // Alt still held, a menu open, or the menu bar selected from the keyboard.
    static bool keyboardMenuInUse()
    {
        if (QGuiApplication::queryKeyboardModifiers() & Qt::AltModifier)
            return true;
        if (qobject_cast<QMenu *>(QApplication::activePopupWidget()))
            return true;
        if (QWidget *window = QApplication::activeWindow()) {
            // The main window knows its menu bar; menuWidget() doesn't create one.
            if (const auto *main = qobject_cast<QMainWindow *>(window))
                return menuBarActive(qobject_cast<QMenuBar *>(main->menuWidget()));
            for (const QMenuBar *bar : window->findChildren<QMenuBar *>()) {
                if (bar->activeAction())
                    return true;
            }
        }
        return false;
    }

    static bool menuBarActive(const QMenuBar *bar) { return bar && bar->activeAction(); }

    // Whether the widget paints a mnemonic underline: menu bars and menus
    // always, other widgets only when their text has an '&'.
    static bool drawsMnemonics(QWidget *widget)
    {
        if (qobject_cast<QMenuBar *>(widget) || qobject_cast<QMenu *>(widget))
            return true;
        if (const auto *button = qobject_cast<QAbstractButton *>(widget))
            return button->text().contains(u'&');
        if (const auto *label = qobject_cast<QLabel *>(widget))
            return label->text().contains(u'&');
        if (const auto *group = qobject_cast<QGroupBox *>(widget))
            return group->title().contains(u'&');
        if (const auto *tabs = qobject_cast<QTabBar *>(widget)) {
            for (int i = 0; i < tabs->count(); ++i) {
                if (tabs->tabText(i).contains(u'&'))
                    return true;
            }
        }
        return false;
    }

    void setMnemonicsShown(bool shown)
    {
        if (shown == m_mnemonicsShown)
            return;
        m_mnemonicsShown = shown;
        for (QWidget *widget : QApplication::allWidgets()) {
            if (widget->isVisible() && drawsMnemonics(widget))
                widget->update();
        }
    }

    bool m_mnemonicsShown = false;
    mutable int m_etchDisabled = -1; // -1 = not looked up yet
    bool m_watchingSettings = false;
};

// @name placeholders are replaced with theme colours in apply().
const char *styleSheet = R"(
QMainWindow::separator { background: @divider; width: 1px; height: 1px; }

/* Menus share the chrome colour, with a quiet hover instead of a navy highlight. */
QMenuBar { background: @menuBar; border-bottom: 1px solid @divider; padding: 1px 0 1px 4px; spacing: 0px; }
QMenuBar::item { padding: 3px 8px; margin: 0; border-radius: 2px; background: transparent; color: @text; }
QMenuBar::item:selected, QMenuBar::item:pressed { background: @menuHover; color: @menuHoverText; }

QMenu { background: @menu; border: 1px solid @divider; padding: 3px 0; }
QMenu::item { padding: 4px 24px 4px 26px; color: @text; }
QMenu::item:selected { background: @menuHover; color: @menuHoverText; }
QMenu::item:disabled { color: #aaa59b; }
QMenu::item:disabled:selected { background: transparent; }
QMenu::separator { height: 1px; background: @divider; margin: 3px 0; }
QMenu::indicator { width: 12px; height: 12px; left: 8px; }
QMenu::indicator:checked { image: url(:/vn/icons/check.svg); }
QMenu::indicator:unchecked { image: none; }
QMenu::right-arrow { image: url(:/vn/icons/chevron-right.svg); width: 8px; height: 8px; right: 8px; }

/* The zoom cell's popup: a menu-coloured panel with a slider. */
#ZoomPopup, #ReadPopup, #ReadChipPreview, #PrefInfoPopup { background: @menu; border: 1px solid @divider; border-radius: 3px; }
#ZoomPopup QLabel, #ReadPopup QLabel, #PrefInfoPopup QLabel { color: @text; }
#ZoomPopup QToolButton#ZoomStep, #ReadPopup QToolButton#ZoomStep { border: none; border-radius: 3px; padding: 0 5px; color: @text; }
#ZoomPopup QToolButton#ZoomStep:hover, #ReadPopup QToolButton#ZoomStep:hover { background: @panelTitle; }
#ZoomPopup QSlider::groove:horizontal, #ReadPopup QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: @divider; }
#ZoomPopup QSlider::sub-page:horizontal, #ReadPopup QSlider::sub-page:horizontal { height: 4px; border-radius: 2px; background: @switchOn; }
#ZoomPopup QSlider::handle:horizontal, #ReadPopup QSlider::handle:horizontal { width: 10px; margin: -6px 0; border-radius: 3px; background: @button; border: 1px solid @divider; }

#TabStrip { background: @tabStrip; }
QTabBar { background: transparent; }
QTabBar::tab { background: @inactiveTab; color: @inactiveTabText; border: none; border-right: 1px solid @divider;
               border-bottom: 1px solid @divider; padding: 0 6px 0 12px; height: 31px; }
QTabBar::tab:selected { background: @activeTab; color: @text; border-top: 2px solid @accent; border-bottom: none; height: 30px; }
QTabBar::close-button { image: url(:/vn/icons/close.svg); subcontrol-position: right; margin-left: 4px; }
QTabBar::close-button:hover { image: url(:/vn/icons/close-hover.svg); }
QTabBar QToolButton { background: @tabStrip; border: none; }

QToolButton#IconButton { border: none; border-radius: 3px; }
QToolButton#IconButton:hover { background: @panelTitle; }
QToolButton#IconButton:checked { background: @panelTitle; }

#OutlineTitle { background: @panelTitle; }
#OutlineTitle QLabel { color: #000000; }
#OutlineTitle QToolButton { border: none; border-radius: 2px; color: @text; }
#OutlineTitle QToolButton:hover { background: @statusBar; }
QTreeWidget { background: @sideBar; border: none; outline: 0; }
QTreeWidget::item { padding: 2px 0; color: @text; }
QTreeWidget::item:hover, QTreeWidget::branch:hover { background: @sideBarHover; }
QTreeWidget::item:selected, QTreeWidget::branch:selected { background: @selection; color: @selectionText; }

#FindBar { background: @sideBar; border: 1px solid @divider; border-top: none; }
#FindInput { background: @editor; border: 1px solid @divider; border-radius: 2px; }
#FindInput[focused="true"] { border-color: @switchOn; }
#FindInput[error="true"] { border-color: #cd3131; }
#FindInput QLineEdit { background: transparent; border: none; padding: 2px 0; }
QToolButton#FindOption { color: @text; padding: 0 3px; border: 1px solid transparent; border-radius: 2px; }
QToolButton#FindOption:hover { background: @sideBar; }
QToolButton#FindOption:checked { background: @panelTitle; border-color: @accentBorder; color: @accent; }
QToolButton#FindAction, QToolButton#FindToggle { border: none; border-radius: 3px; }
QToolButton#FindAction:hover, QToolButton#FindToggle:hover { background: @panelTitle; }
QToolButton#FindAction:checked { background: @panelTitle; }
QLabel#FindCount { color: #444444; padding-left: 4px; }
QLabel#FindCount[empty="true"] { color: #cd3131; }
QPushButton#FindButton { background: @button; border: 1px solid @divider; border-radius: 2px; padding: 2px 8px; }
QPushButton#FindButton:hover { background: @buttonHover; }
QPushButton#FindButton:pressed { background: @panelTitle; }

#RemoteImageBanner, #RareImageBanner, #AlgorithmBanner, #ItemNote { background: @sideBar; border-bottom: 1px solid @divider; }

/* A figure floating over the window (FigureLightbox). */
#LightboxCard { background: @editor; border: 1px solid @divider; border-radius: 6px; }
#LightboxHeader { background: @sideBar; border-bottom: 1px solid @divider; border-top-left-radius: 5px; border-top-right-radius: 5px; }
QLabel#LightboxTitle { color: @text; }
QPushButton[lightboxButton="true"] { background: @button; color: @text; border: 1px solid @divider; border-radius: 3px; padding: 0 14px; }
QPushButton[lightboxButton="true"]:hover { background: @buttonHover; }
QPushButton[lightboxButton="true"]:pressed { background: @panelTitle; }
QPushButton[lightboxButton="true"]:focus { border-color: @switchOn; }
QToolButton#LightboxClose { background: transparent; color: @text; border: 1px solid transparent; border-radius: 3px; font-size: 18px; }
QToolButton#LightboxClose:hover { background: @panelTitle; }
QToolButton#LightboxClose:focus { border-color: @switchOn; }
QPushButton#BannerButton { background: @button; border: 1px solid @divider; border-radius: 2px; padding: 2px 10px; }
QPushButton#BannerButton:hover { background: @buttonHover; }
QPushButton#BannerButton:pressed { background: @panelTitle; }

#TableToolbar, #FigureBar, #CodeBar { background: @surface; border: 1px solid @divider; border-radius: 3px; }
QToolButton#TableToolButton { background: transparent; border: 1px solid transparent; border-radius: 2px; padding: 2px 6px; }
QToolButton#TableToolButton:hover { background: @buttonHover; }
QToolButton#TableToolButton:pressed, QToolButton#TableToolButton:checked { background: @panelTitle; }
QToolButton#TableToolButton:disabled { color: @mutedText; }
QToolButton#TableToolButton::menu-indicator { image: none; }
#FigureBar QLabel#FigureBarPercent { color: @mutedText; padding: 0 4px; }

#Welcome { background: @editor; }
#Welcome QLabel#WelcomeTitle { color: @mutedText; }
#Welcome QLabel#WelcomeHeading { color: @mutedText; font-weight: 600; padding-top: 4px; }
#Welcome QLabel#WelcomeKey { color: @mutedText; }
#Welcome QPushButton#WelcomeLink { color: @accent; background: transparent; border: none; padding: 2px 0; text-align: left; }
#Welcome QPushButton#WelcomeLink:hover { text-decoration: underline; }

QScrollBar:vertical { background: @editor; width: 12px; margin: 0; border-left: 1px solid @sideBar; }
QScrollBar:horizontal { background: @editor; height: 12px; margin: 0; border-top: 1px solid @sideBar; }
QScrollBar::handle { background: @panelTitle; border-radius: 0; }
QScrollBar::handle:hover { background: @divider; }
QScrollBar::handle:vertical { min-height: 24px; margin: 0 2px; }
QScrollBar::handle:horizontal { min-width: 24px; margin: 2px 0; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; border: none; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }

/* Preferences */
#PreferencesDialog, #PrintDialog { background: @statusBar; }
#PrefFrame { background: @surface; border: 1px solid @divider; }
#PrefCategories { background: @sideBar; border: none; border-right: 1px solid @divider; outline: 0; }
#PrintPreviewPane { background: @sideBar; border: none; border-left: 1px solid @divider; }
#PrintItems { border-right: 1px solid @divider; }
#PrintPreviewScroll, #PrintPreviewScroll > QWidget#qt_scrollarea_viewport { background: @sideBar; border: none; }
#PrefCategories::item { padding: 8px 14px; color: @text; }
#PrefCategories::item:hover { background: @sideBarHover; }
#PrefCategories::item:selected { background: @selection; color: @selectionText; font-weight: bold; }
#PrefScroll { background: @surface; border: none; }
#PrefPage { background: @surface; }
#PrefPage QLabel, #PrefRow QLabel, #PrintPreviewPane QLabel { background: transparent; color: @text; }
QLabel#PrefHeading { font-size: 14px; font-weight: bold; }
QLabel#PrefMuted { color: @mutedText; }
QLabel[warning="true"] { color: @warning; }

#PreferencesDialog QLineEdit, #PrintDialog QLineEdit { background: @editor; border: 1px solid @divider; border-radius: 3px; padding: 0 8px;
                               min-height: 24px; selection-background-color: @selection; selection-color: @selectionText; }
#PreferencesDialog QLineEdit:focus, #PrintDialog QLineEdit:focus { border-color: @switchOn; }
#PreferencesDialog QComboBox, #PrintDialog QComboBox { combobox-popup: 0; background: @editor; border: 1px solid @divider; border-radius: 3px;
                               padding: 0 8px; min-height: 24px; color: @text; }
#PreferencesDialog QComboBox:focus, #PreferencesDialog QComboBox:on, #PrintDialog QComboBox:focus, #PrintDialog QComboBox:on { border-color: @switchOn; }
#PreferencesDialog QComboBox::drop-down, #PrintDialog QComboBox::drop-down { border: none; width: 22px; }
#PreferencesDialog QComboBox::down-arrow, #PrintDialog QComboBox::down-arrow { image: url(:/vn/icons/chevron-down.svg); width: 8px; height: 8px; }
#PreferencesDialog QComboBox QAbstractItemView, #PrintDialog QComboBox QAbstractItemView { background: @editor; border: 1px solid @divider; outline: 0;
                                                 selection-background-color: @menuHover; selection-color: @menuHoverText; }
#PreferencesDialog QComboBox QAbstractItemView::item, #PrintDialog QComboBox QAbstractItemView::item { min-height: 24px; padding: 0 8px; color: @text; }
#PreferencesDialog QComboBox QAbstractItemView::item:hover, #PreferencesDialog QComboBox QAbstractItemView::item:selected, #PrintDialog QComboBox QAbstractItemView::item:hover, #PrintDialog QComboBox QAbstractItemView::item:selected { background: @menuHover; color: @menuHoverText; }

#PreferencesDialog QPushButton, #PrintDialog QPushButton { background: @button; border: 1px solid @divider; border-radius: 3px; padding: 3px 14px; }
#PreferencesDialog QPushButton:hover, #PrintDialog QPushButton:hover { background: @buttonHover; }
#PreferencesDialog QPushButton:pressed, #PrintDialog QPushButton:pressed { background: @panelTitle; }
#PreferencesDialog QPushButton:focus, #PrintDialog QPushButton:focus { border-color: @switchOn; }
#PreferencesDialog QPushButton[link="true"] { background: transparent; border: none; color: @accent; padding: 3px 0; }
#PreferencesDialog QPushButton[link="true"]:hover { text-decoration: underline; }
#PreferencesDialog QToolButton[prefSmall="true"], #PrintDialog QToolButton[prefSmall="true"] { background: @button; border: 1px solid @divider; border-radius: 3px; color: @text; }
#PreferencesDialog QToolButton[prefSmall="true"]:hover, #PrintDialog QToolButton[prefSmall="true"]:hover { background: @buttonHover; }
#PreferencesDialog QToolButton[prefSmall="true"]:pressed, #PrintDialog QToolButton[prefSmall="true"]:pressed { background: @panelTitle; }
#PreferencesDialog QPushButton[shortcutCell="true"] { background: @editor; border: 1px solid @divider; border-radius: 3px;
                                                       padding: 1px 6px; text-align: left; }
#PreferencesDialog QPushButton[shortcutCell="true"][empty="true"] { color: @mutedText; }
#PreferencesDialog QPushButton[shortcutCell="true"][modified="true"] { color: @accent; font-weight: bold; }
#PreferencesDialog QPushButton[shortcutCell="true"][capturing="true"] { border-color: @switchOn; color: @text; font-weight: normal; }
#PrintDialog QPushButton:disabled, #PrintDialog QToolButton[prefSmall="true"]:disabled { color: @mutedText; }
#PrintDialog QLabel#PrintStatus { color: @mutedText; }
/* The Print window's tabs: compact, the selected one joined to its pane under
   a line of the accent. Scoped to the window (the editor's tabs above stay). */
#PrintDialog QTabWidget::pane { border: 1px solid @divider; background: @surface; top: -1px; }
#PrintDialog QTabBar::tab { background: @statusBar; color: @text; border: 1px solid @divider; padding: 0 10px;
                            height: 22px; margin-right: -1px; }
#PrintDialog QTabBar::tab:selected { background: @surface; border-bottom-color: @surface; border-top: 2px solid @switchOn;
                                     height: 21px; }
#PrintDialog QTabBar::tab:!selected:hover { background: @buttonHover; }
#PrintDialog QTabBar::tab:disabled { color: @mutedText; }
#PrintDialog QComboBox:disabled { color: @mutedText; background: @surface; }
#PrintDialog QToolButton#otherSizesButton { border: none; border-radius: 3px; background: transparent; }
#PrintDialog QToolButton#otherSizesButton:hover { background: @buttonHover; }

/* Customize Colors */
#CustomizeColorsDialog { background: @statusBar; }
#CustomizeColorsDialog QLabel { color: @text; }
#CustomizeColorsDialog QLabel:disabled { color: @mutedText; }
#CustomizeColorsDialog QComboBox { background: @editor; border: 1px solid @divider; border-radius: 3px; padding: 0 8px;
                                   min-height: 24px; color: @text; }
#CustomizeColorsDialog QComboBox:focus, #CustomizeColorsDialog QComboBox:on { border-color: @switchOn; }
#CustomizeColorsDialog QComboBox::drop-down { border: none; width: 22px; }
#CustomizeColorsDialog QComboBox::down-arrow { image: url(:/vn/icons/chevron-down.svg); width: 8px; height: 8px; }
#CustomizeColorsDialog QComboBox QAbstractItemView { background: @editor; border: 1px solid @divider; outline: 0;
                                                     selection-background-color: @menuHover; selection-color: @menuHoverText; }
#CustomizeColorsDialog QPushButton { background: @button; border: 1px solid @divider; border-radius: 3px; padding: 3px 14px; color: @text; }
#CustomizeColorsDialog QPushButton:hover { background: @buttonHover; }
#CustomizeColorsDialog QPushButton:pressed { background: @panelTitle; }
#CustomizeColorsDialog QPushButton:focus { border-color: @switchOn; }
#CustomizeColorsDialog QPushButton:disabled { color: @mutedText; }
/* The colour pickers read as drop-downs, so their field takes the Editor colour like other drop-down fields. */
#CustomizeColorsDialog QPushButton#BackgroundButton, #CustomizeColorsDialog QPushButton#ForegroundButton { background: @editor; padding: 3px 28px 3px 8px; }
#CustomizeColorsDialog QPushButton#BackgroundButton:hover, #CustomizeColorsDialog QPushButton#ForegroundButton:hover { background: @editor; border-color: @switchOn; }
#CustomizeColorsDialog QPushButton#BackgroundButton:disabled, #CustomizeColorsDialog QPushButton#ForegroundButton:disabled { background: @button; }

QStatusBar { background: @statusBar; border-top: 1px solid @divider; min-height: 22px; }
QStatusBar::item { border: none; }
QStatusBar QLabel { color: @text; }
)";

} // namespace

QList<ThemeInfo> themes()
{
    return themeList();
}

QString currentThemeId()
{
    const QString id = Settings::instance().text(key::theme);
    for (const ThemeInfo &info : themeList()) {
        if (info.id == id)
            return id;
    }
    return themeList().first().id;
}

QString themeLabel(const QString &themeId)
{
    for (const ThemeInfo &info : themeList()) {
        if (info.id == themeId)
            return info.label;
    }
    return themeId;
}

QString roleName(Role role)
{
    return QLatin1String(roleTable[size_t(role)].name);
}

QColor color(Role role)
{
    if (s_paper > 0)
        return defaultColor(themeList().first().id, role);
    if (!s_colorsBuilt)
        rebuildColors();
    return s_colors[size_t(role)];
}

QColor defaultColor(const QString &themeId, Role role)
{
    const RoleInfo &info = roleTable[size_t(role)];
    return QColor(themeId == QLatin1String("standard")  ? info.standard
                  : themeId == QLatin1String("classic") ? info.classic
                                                        : info.modern);
}

PaperColors::PaperColors()
{
    ++s_paper;
}

PaperColors::~PaperColors()
{
    --s_paper;
}

Notifier &notifier()
{
    static Notifier instance;
    return instance;
}

UpdateBlocker::UpdateBlocker()
{
    ++s_blockers;
}

UpdateBlocker::~UpdateBlocker()
{
    if (--s_blockers == 0 && s_pending && s_app) {
        s_pending = false;
        apply(*s_app);
    }
}

// The bundled fonts, registered once: Selawik, Microsoft's open-source
// stand-in for Segoe UI with nearly the same widths, and Inconsolata, which
// was modelled on Consolas; its SemiExpanded cut has the same character width.
// (Segoe UI and Consolas may not be redistributed.) They are the default text
// and code fonts on every system, so a document lays out the same everywhere.
static void addBundledFonts()
{
    static const bool added = [] {
        for (const char *style : {"Selawik-Regular", "Selawik-Semibold", "Selawik-Bold",
                                  "Inconsolata-SemiExpanded", "Inconsolata-SemiExpandedBold"})
            QFontDatabase::addApplicationFont(QStringLiteral(":/vn/fonts/%1.ttf").arg(QLatin1StringView(style)));
        for (const char *style : {"lmroman10-regular", "lmroman10-bold", "lmroman10-italic", "lmroman10-bolditalic",
                                  "lmmono10-regular"})
            QFontDatabase::addApplicationFont(QStringLiteral(":/vn/fonts/%1.otf").arg(QLatin1StringView(style)));
        return true;
    }();
    Q_UNUSED(added);
}

// The OS's UI font and size: on GTK desktops read from GSettings (our Qt
// can't), elsewhere what Qt's platform theme reports. Behind it, for a missing
// font and for scripts it lacks, Segoe UI, or where that is not installed the
// bundled Selawik; fontconfig still falls back further, e.g. for CJK.
static void setUiFont(QApplication &app)
{
    addBundledFonts();
    QString fallback = QStringLiteral("Segoe UI");
    if (!QFontDatabase::hasFamily(fallback))
        fallback = QStringLiteral("Selawik");
    QFont font = desktop::uiFont().value_or(QApplication::font());
    QStringList families = font.families();
    if (families.isEmpty())
        families.append(font.family());
    // Qt's generic Unix theme names this placeholder when it has no desktop font.
    families.removeAll(QStringLiteral("Sans Serif"));
    families.append(fallback);
    families.removeDuplicates();
    font.setFamilies(families);
    app.setFont(font);
}

void apply(QApplication &app)
{
    if (s_app != &app) {
        s_app = &app;
        setUiFont(app);
        app.setStyle(new AppStyle);
        QObject::connect(&Settings::instance(), &Settings::changed, &app, &onSettingChanged);
    }
    rebuildColors();

    QPalette p;
    p.setColor(QPalette::Window, color(Role::sideBar));
    p.setColor(QPalette::WindowText, color(Role::text));
    p.setColor(QPalette::Base, color(Role::editor));
    p.setColor(QPalette::AlternateBase, color(Role::activeBlock));
    p.setColor(QPalette::Text, color(Role::text));
    p.setColor(QPalette::Button, color(Role::button));
    p.setColor(QPalette::ButtonText, color(Role::text));
    p.setColor(QPalette::Highlight, color(Role::selection));
    p.setColor(QPalette::HighlightedText, color(Role::selectionText));
    p.setColor(QPalette::Link, color(Role::accent));
    p.setColor(QPalette::PlaceholderText, color(Role::mutedText));
    p.setColor(QPalette::ToolTipBase, color(Role::surface));
    p.setColor(QPalette::ToolTipText, color(Role::text));
    p.setColor(QPalette::Mid, color(Role::divider));
    p.setColor(QPalette::Light, Qt::white); // The etch under disabled text.
    p.setColor(QPalette::Dark, color(Role::divider));
    p.setColor(QPalette::Disabled, QPalette::Text, color(Role::mutedText));
    p.setColor(QPalette::Disabled, QPalette::WindowText, color(Role::mutedText));
    p.setColor(QPalette::Disabled, QPalette::ButtonText, color(Role::mutedText));
    app.setPalette(p);

    // Longest names first so that @menuHover is not read as @menu + "Hover".
    QList<Role> roles;
    for (int i = 0; i < int(Role::Count); ++i)
        roles.append(Role(i));
    std::sort(roles.begin(), roles.end(),
              [](Role a, Role b) { return roleName(a).size() > roleName(b).size(); });
    QString sheet = QString::fromLatin1(styleSheet);
    for (const Role role : roles)
        sheet.replace(u'@' + roleName(role), hex(color(role)));
    // There is no role for warnings: a dark red on light surfaces, a light
    // orange-red on dark ones (custom colours can make a surface dark).
    sheet.replace(QStringLiteral("@warning"),
                  color(Role::surface).lightness() >= 128 ? QStringLiteral("#a33a1c") : QStringLiteral("#ff8a65"));
    app.setStyleSheet(sheet);

    // Widgets that paint with theme::color() do not see a palette change when
    // only a role outside the palette changed.
    for (QWidget *widget : QApplication::allWidgets())
        widget->update();
    notifier().changed();
}

// Default sizes, the same on every system (a size taken from the system would
// lay documents out differently on each). They are what Windows gives: its UI
// font is 9 pt (Segoe UI at 96 dpi; Qt's Windows theme takes its fixed-pitch
// font at the same size), and text was the UI font 15% larger.
static constexpr int defaultCodePoints = 9;
static constexpr qreal defaultTextPoints = 9 * 1.15;

// Hinting only up and down, so that characters keep their design widths and
// lines break at the same words everywhere. Full hinting (the default of Qt's
// FreeType engine on Windows and of some Linux setups, and what DirectWrite
// makes of the default at 100%) rounds each width to whole pixels.
static constexpr QFont::HintingPreference documentHinting = QFont::PreferVerticalHinting;

// The width to ask for so that the bundled Inconsolata SemiExpanded is used,
// unstretched. Asking for none would let an Inconsolata the user installed
// win (Qt prefers the width closest to normal), but each font database reads
// the cut's width its own way (fontconfig as 113, DirectWrite and FreeType as
// 112, Core Text as expanded, 125, or not at all, GDI not at all), and asking
// for another than the one read makes Qt stretch the glyphs to make up the
// difference. So the widths are tried once, and the first that gives the
// cut's own character width (0.55 of the size, Consolas's) is kept.
static int bundledCodeStretch()
{
    static const int stretch = [] {
        for (const int candidate : {113, 112, 125, 100}) {
            QFont font;
            font.setFamilies({QStringLiteral("Inconsolata")});
            font.setStretch(candidate);
            font.setPixelSize(100);
            font.setHintingPreference(QFont::PreferNoHinting);
            if (QFontInfo(font).family() == QLatin1String("Inconsolata")
                && qRound(QFontMetricsF(font).horizontalAdvance(u'M')) == 55)
                return candidate;
        }
        return int(QFont::AnyStretch);
    }();
    return stretch;
}

// The code font with no font chosen (family) and no size: what editorFont()
// gives by default, and what Preferences resets to. The system's fixed-pitch
// font stays behind it for characters the chosen font lacks.
static QFont builtInEditorFont(const QString &family)
{
    addBundledFonts();
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(defaultCodePoints);
    if (!family.isEmpty()) {
        font.setFamilies({family, font.family()});
    } else {
        font.setFamilies({QStringLiteral("Inconsolata"), font.family()});
        font.setStretch(bundledCodeStretch());
    }
    font.setStyleHint(QFont::Monospace);
    font.setHintingPreference(documentHinting);
    return font;
}

QFont defaultEditorFont()
{
    return builtInEditorFont({});
}

QFont editorFont()
{
    QFont font = builtInEditorFont(Settings::instance().text(key::fontFamily));
    if (const qreal size = Settings::instance().value(key::fontSize).toDouble(); size > 0)
        font.setPointSizeF(size);
    return font;
}

// Selawik, then the UI font's families for scripts it lacks (it covers
// Latin-script languages only), then the system's own fallback.
QFont defaultTextFont()
{
    addBundledFonts();
    QFont font = QApplication::font();
    QStringList families = font.families();
    if (families.isEmpty())
        families.append(font.family());
    families.prepend(QStringLiteral("Selawik"));
    families.removeDuplicates();
    font.setFamilies(families);
    font.setWeight(QFont::Normal);
    font.setStyle(QFont::StyleNormal);
    font.setPointSizeF(defaultTextPoints);
    font.setHintingPreference(documentHinting);
    return font;
}

QFont textFont()
{
    const Settings &settings = Settings::instance();
    QFont font = defaultTextFont();
    if (const QString family = settings.text(key::textFontFamily); !family.isEmpty())
        font.setFamily(family);
    if (const qreal size = settings.value(key::textFontSize).toDouble(); size > 0)
        font.setPointSizeF(size);
    return font;
}

QFont algorithmFont(const QFont &text)
{
    addBundledFonts();
    QFont font = text;
    QStringList families = text.families();
    // (By its family, and by its style's own name, as Windows's GDI has it.)
    families = QStringList{QStringLiteral("Latin Modern Roman"), QStringLiteral("LM Roman 10")} + families;
    font.setFamilies(families);
    return font;
}

qreal screenPointScale()
{
    // (Only exactly 72: a Linux screen set to another font dpi on purpose
    // keeps the size it gives.)
    const QScreen *screen = QGuiApplication::primaryScreen();
    return screen && qRound(screen->logicalDotsPerInchY()) == 72 ? 96.0 / 72 : 1.0;
}

KSyntaxHighlighting::Repository &syntaxRepository()
{
    static KSyntaxHighlighting::Repository repository;
    static const bool themesAdded = [] {
        repository.addCustomSearchPath(QStringLiteral(":/vn"));
        return true;
    }();
    Q_UNUSED(themesAdded);
    return repository;
}

KSyntaxHighlighting::Theme syntaxTheme()
{
    const auto theme = syntaxRepository().theme(QStringLiteral("Light Grey Warm"));
    return theme.isValid() ? theme : syntaxRepository().defaultTheme(KSyntaxHighlighting::Repository::LightTheme);
}

namespace {

// WCAG's contrast ratio of two colours: 4.5 and more is readable text.
qreal contrast(const QColor &a, const QColor &b)
{
    const auto luminance = [](const QColor &c) {
        const auto part = [](qreal v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * part(c.redF()) + 0.7152 * part(c.greenF()) + 0.0722 * part(c.blueF());
    };
    const qreal x = luminance(a) + 0.05;
    const qreal y = luminance(b) + 0.05;
    return qMax(x, y) / qMin(x, y);
}

QColor mixed(const QColor &a, const QColor &b, qreal share)
{
    return QColor::fromRgbF(float(a.redF() * (1 - share) + b.redF() * share),
                            float(a.greenF() * (1 - share) + b.greenF() * share),
                            float(a.blueF() * (1 - share) + b.blueF() * share));
}

QColor noteHue(int kind)
{
    using Style = KSyntaxHighlighting::Theme;
    if (kind <= 1)
        return color(Role::accent);
    const Style::TextStyle style = kind == 2   ? Style::Comment
                                   : kind == 3 ? Style::SpecialString
                                   : kind == 4 ? Style::Annotation
                                               : Style::Alert;
    return QColor::fromRgba(syntaxTheme().textColor(style));
}

// `hue`, moved towards black or white as far as it takes to read it on
// `background` (a contrast of 4.5, as WCAG asks for text).
QColor readable(const QColor &hue, const QColor &background)
{
    const QColor away = contrast(Qt::black, background) >= contrast(Qt::white, background) ? QColor(Qt::black)
                                                                                           : QColor(Qt::white);
    QColor result = hue;
    for (int step = 1; step <= 10 && contrast(result, background) < 4.5; ++step)
        result = mixed(hue, away, step / 10.0);
    return result;
}

} // namespace

QColor documentGrey(const QColor &grey)
{
    const QColor background = color(Role::editor);
    return contrast(grey, background) >= 4.5 ? grey : readable(color(Role::mutedText), background);
}

QColor noteBackground(int kind)
{
    return mixed(color(Role::editor), noteHue(kind), 0.07);
}

QColor noteColor(int kind)
{
    return readable(noteHue(kind), noteBackground(kind));
}

} // namespace vn::theme
