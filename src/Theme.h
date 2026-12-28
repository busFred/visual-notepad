// Colour themes: two built-in sets of colours plus per-theme user overrides.
#pragma once

#include <QColor>
#include <QFont>
#include <QObject>

class QApplication;

namespace KSyntaxHighlighting {
class Repository;
class Theme;
} // namespace KSyntaxHighlighting

namespace vn::theme {

enum class Role {
    // Chrome
    menuBar,
    menu, // Popup background
    menuHover,
    menuHoverText,
    tabStrip,
    statusBar,
    activeTab,
    inactiveTab,
    inactiveTabText,
    sideBar,
    sideBarHover,
    panelTitle,
    divider,
    surface, // Preferences page and tooltips
    button, // Push buttons
    buttonHover,
    // Content
    editor,
    text,
    selection,
    selectionText,
    accent,
    accentBorder,
    switchOn,
    activeBlock,
    currentLine,
    codeBlock,
    gutterText,
    gripDots,
    mutedText,
    Count
};

struct ThemeInfo
{
    QString id;    // Stored in view/theme
    QString label; // Shown to the user
};

// Built-in themes; the first is the default.
QList<ThemeInfo> themes();
// The theme selected by view/theme; unknown ids fall back to the default.
QString currentThemeId();
QString themeLabel(const QString &themeId);

// Name used in settings keys ("colors/<theme>/<role>") and the style sheet.
QString roleName(Role role);
// Colour of the current theme, including the user's overrides.
QColor color(Role role);
// The grey a rendered document sets quotes and footnotes apart with: `grey`
// where it can be read on the editor's background, else (dark colours)
// Role::mutedText, made readable if it is not either.
QColor documentGrey(const QColor &grey);
// The colour of a note box in Markdown (core::Block::note: 1 note, 2 tip, 3
// important, 4 warning, 5 caution), for its label, icon and line: the accent
// or a colour of the code highlighting, made lighter or darker where it would
// not be readable on noteBackground().
QColor noteColor(int kind);
// The tint behind the box: the editor's colour with a little of that one.
QColor noteBackground(int kind);
// Built-in colour of a theme, ignoring overrides.
QColor defaultColor(const QString &themeId, Role role);

// While one is alive, color() gives the default theme's own colours (the
// user's overrides and theme left out): what printing puts on white paper,
// whatever the screen shows. Nothing is repainted or announced; for the GUI
// thread, around laying out and painting printed pages.
class PaperColors
{
public:
    PaperColors();
    ~PaperColors();
    PaperColors(const PaperColors &) = delete;
    PaperColors &operator=(const PaperColors &) = delete;
};

// Announces that colours changed. apply() emits it after the palette and
// style sheet are replaced; widgets that cache colours or rendered output
// connect to it.
class Notifier : public QObject
{
    Q_OBJECT

Q_SIGNALS:
    void changed();
};
Notifier &notifier();

// While alive, setting changes do not re-apply the theme; it is applied once
// when the last blocker is destroyed. For writing many overrides at once.
class UpdateBlocker
{
public:
    UpdateBlocker();
    ~UpdateBlocker();
    UpdateBlocker(const UpdateBlocker &) = delete;
    UpdateBlocker &operator=(const UpdateBlocker &) = delete;
};

// Sets the Fusion style, palette and style sheet on the application, and keeps
// them current when view/theme or a colour override changes.
void apply(QApplication &app);

// Monospace font for editors.
QFont editorFont();
// Proportional font for rendered Markdown text, before editor zoom.
QFont textFont();
// The font of algorithms (pseudocode) in text of this one: LaTeX's, at the
// same size, as formulas are; this one behind it for scripts it lacks.
QFont algorithmFont(const QFont &text);
// What each is with no font or size chosen in Preferences.
QFont defaultEditorFont();
QFont defaultTextFont();
// How many times larger than this screen's points a document view draws a
// point of text: 96/72 where the screen takes 72 points to the inch, as Qt's
// macOS screens do (a point is a pixel there), else 1. With it a document is
// as many pixels on screen, with the same line breaks, as on Windows and
// Linux at 96 dpi. Fonts and sizes stay in points (Preferences, zoom, print);
// only the document views' fonts are drawn this much larger.
qreal screenPointScale();

// Shared syntax definitions, including the app's own highlighting theme.
KSyntaxHighlighting::Repository &syntaxRepository();
KSyntaxHighlighting::Theme syntaxTheme();

} // namespace vn::theme
