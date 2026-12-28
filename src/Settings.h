// Application settings, stored with QSettings (INI format) and shared by all
// windows. Every change is announced through changed(key).
#pragma once

#include <QColor>
#include <QKeySequence>
#include <QObject>
#include <QVariant>

class QSettings;

namespace vn {

// Valid range of key::pictureCacheMiB (values outside it are clamped on read)
// and its default.
inline constexpr int pictureCacheMinMiB = 16;
inline constexpr int pictureCacheMaxMiB = 2048;
inline constexpr int pictureCacheDefaultMiB = 128;

namespace key {
// Editor
inline constexpr char fontFamily[] = "editor/fontFamily"; // "" = built-in monospace
inline constexpr char fontSize[] = "editor/fontSize";     // points; 0 = system default
inline constexpr char lineNumbers[] = "editor/lineNumbers";
inline constexpr char highlightCurrentLine[] = "editor/highlightCurrentLine";
inline constexpr char drawWhitespace[] = "editor/drawWhitespace";
inline constexpr char tabWidth[] = "editor/tabWidth";
inline constexpr char insertSpaces[] = "editor/insertSpaces";
inline constexpr char detectIndentation[] = "editor/detectIndentation"; // per file, from its content
inline constexpr char wordWrap[] = "editor/wordWrap";
// Line height as VS Code counts it: a multiple of the font size in pixels (the
// line is round(size x factor) high), not of the font's own line height, which
// is 1.2x the size for some fonts and 1.33x for others. Replaces
// "editor/lineSpacing" (below), which Settings converts on first use.
inline constexpr char lineSpacing[] = "editor/lineHeightFactor";
inline constexpr char legacyLineSpacing[] = "editor/lineSpacing"; // old: multiple of the font's line height
inline constexpr char autoClose[] = "editor/autoClose";     // brackets and quotes
inline constexpr char autoSurround[] = "editor/autoSurround"; // wrap selections when typing a bracket or quote
inline constexpr char multiCursorModifier[] = "editor/multiCursorModifier"; // "alt" | "ctrl"
// Markdown
inline constexpr char defaultMode[] = "markdown/defaultMode"; // "source" | "split" | "visual" | "view" (View Only)
inline constexpr char highlightActiveBlock[] = "markdown/highlightActiveBlock";
inline constexpr char syncAnchor[] = "markdown/syncAnchor"; // where Source and Visual line up: "top" | "middle"
inline constexpr char blocksStartCollapsed[] = "markdown/blocksStartCollapsed"; // tables, figures, equations, code
// Read mode (Visual mode, locked): where a tab starts; its bar changes the tab only.
inline constexpr char readColumns[] = "markdown/readColumns";       // 0 = as many as fit (once, when a tab opens), else a count
inline constexpr char readChars[] = "markdown/readChars";           // characters per column, 40 to 100
inline constexpr char readStart[] = "markdown/readStart";           // where a tab opened in View Only starts: "scroll" | "columns"
inline constexpr char scrollChars[] = "markdown/scrollChars";       // View Only in Scroll: characters per line, 50 to 140; 0 = the whole window
// What the view does when the caret passes the last column: "column" | "lines" | "page" (one tab's: its Columns popup).
inline constexpr char caretMove[] = "markdown/caretMove";
inline constexpr char readKeptLines[] = "markdown/readKeptLines";   // lines kept on a page turn, 0 to 5
inline constexpr char justifyText[] = "markdown/justifyText"; // both edges of paragraphs straight: "off" | "columns" (where the view shows them) | "everywhere"
// Two or more pictures with nothing between them: "side" | "large" | "tiles" | "below" (togetherName)
inline constexpr char picturesTogether[] = "markdown/picturesTogether";
inline constexpr char enlargePictures[] = "markdown/enlargePictures"; // a picture shown small grows when pointed at
inline constexpr char breaks[] = "markdown/breaks";
inline constexpr char linkify[] = "markdown/linkify";
inline constexpr char typographer[] = "markdown/typographer";
inline constexpr char frontMatter[] = "markdown/frontMatter"; // "hide" | "code" | "table"
inline constexpr char textFontFamily[] = "markdown/textFontFamily"; // "" = system UI font
inline constexpr char textFontSize[] = "markdown/textFontSize";     // points; 0 = UI size x 1.15
// As lineSpacing, for the Visual view's text: a multiple of the text font size.
inline constexpr char textLineHeight[] = "markdown/textLineHeightFactor";
inline constexpr char legacyTextLineHeight[] = "markdown/textLineHeight"; // old: multiple of the font's line height
inline constexpr char renderMath[] = "markdown/renderMath";
inline constexpr char mathWithoutSandbox[] = "markdown/mathWithoutSandbox";
inline constexpr char mathMacros[] = "markdown/mathMacros"; // QVariantMap command -> expansion
inline constexpr char mermaidTheme[] = "markdown/mermaidTheme"; // "auto" | "base" | "default" | ...
// Text size in diagrams, points as body text of that size has; 0 = the diagram
// theme's own (about 10.5 pt). A diagram's own %%{init}%% line overrides it.
inline constexpr char diagramFontSize[] = "markdown/diagramFontSize";
// Not in Preferences: "merman" (Mermaid's own layout) or "legacy" for the
// renderer before it (mermaid-rs-renderer), as a fallback; read at start.
inline constexpr char mermaidRenderer[] = "markdown/mermaidRenderer";
inline constexpr char rareImages[] = "markdown/rareImages"; // "ask" | "always" | "never"
inline constexpr char remoteImages[] = "markdown/remoteImages"; // "ask" | "never"
inline constexpr char pasteImageFolder[] = "markdown/pasteImageFolder";
inline constexpr char updateLinksOnPaste[] = "markdown/updateLinksOnPaste";
inline constexpr char validateLinks[] = "markdown/validateLinks";
// Performance
inline constexpr char pictureCacheMiB[] = "performance/pictureCacheMiB"; // see pictureCacheMinMiB/MaxMiB
// Files
inline constexpr char restoreUnsaved[] = "files/restoreUnsaved";
inline constexpr char restoreSession[] = "files/restoreSession";
inline constexpr char rememberRecent[] = "files/rememberRecent";
inline constexpr char autoSave[] = "files/autoSave"; // "off" | "afterDelay" | "onFocusChange"
inline constexpr char newFileLanguage[] = "files/newFileLanguage"; // "markdown" | "plaintext"
inline constexpr char encoding[] = "files/encoding"; // "utf8" | "utf8bom" | "utf16le"
inline constexpr char guessEncoding[] = "files/guessEncoding";
inline constexpr char legacyEncoding[] = "files/legacyEncoding"; // codec name; "" = automatic (system)
inline constexpr char lineEnding[] = "files/lineEnding"; // "auto" | "lf" | "crlf"
// View
inline constexpr char statusBar[] = "view/statusBar";
inline constexpr char outline[] = "view/outline";
inline constexpr char zoom[] = "view/zoom"; // percent
inline constexpr char theme[] = "view/theme"; // "modern" | "standard" | "classic"
inline constexpr char lastTabClosed[] = "view/lastTabClosed"; // "keep" | "close"
inline constexpr char externalFilesWindow[] = "view/externalFilesWindow"; // "active" | "new"
// Where a picture, diagram, table or equation clicked in the Visual view opens:
// over the window, the rest dimmed ("float"), in a tab beside the document
// ("tab") or in a window of its own ("window").
inline constexpr char figureClick[] = "view/figureClick";
// Print window: the last choices, for every file (not per file).
inline constexpr char printHeader[] = "print/header"; // "none" | "fileName" | "fileNameAndDate" | "filePath" | "date" | "documentTitle"
inline constexpr char printFooter[] = "print/footer"; // "none" | "pageNumber" | "pageOfTotal" | "fileNameAndPage"
inline constexpr char printLineNumbers[] = "print/lineNumbers";
inline constexpr char printWrap[] = "print/wrap";
inline constexpr char printFontSize[] = "print/fontSize"; // points
inline constexpr char printMargins[] = "print/margins"; // "normal" | "narrow" | "wide"
inline constexpr char printOrientation[] = "print/orientation"; // "portrait" | "landscape"
inline constexpr char printPaper[] = "print/paper"; // QPageSize::key(), e.g. "A4"; unset: the printer's or the locale's
// Markdown files: their own header choice (Document title by default), and how they print.
inline constexpr char printMarkdownHeader[] = "print/markdownHeader"; // as printHeader
inline constexpr char printMarkdown[] = "print/markdown"; // "visual" | "source"
inline constexpr char printColumns[] = "print/columns"; // 1 | 2
inline constexpr char printLinkAddresses[] = "print/linkAddresses";
inline constexpr char printTextSize[] = "print/textSize"; // percent of the Visual view's text size
// The Print window's choices last used for a Markdown file, as a print settings
// file has them (print::PrintSettings::toJson), as JSON: for the newer
// choices (the keys above win for theirs).
inline constexpr char printMore[] = "print/more";
// Not a preference: announced through changed() when the list changes.
inline constexpr char recentFiles[] = "state/recentFiles";
// Shortcut overrides live under "shortcuts/<command id>".
inline constexpr char shortcutsGroup[] = "shortcuts/";
// Colour overrides live under "colors/<theme id>/<role>" as "#RRGGBB".
inline constexpr char colorsGroup[] = "colors/";
} // namespace key

class Settings : public QObject
{
    Q_OBJECT

public:
    static Settings &instance();

    QVariant value(const char *key) const;
    void setValue(const char *key, const QVariant &value);
    // Restores the default (removes the stored value).
    void reset(const char *key);
    QVariant defaultValue(const char *key) const;

    bool flag(const char *key) const { return value(key).toBool(); }
    int number(const char *key) const { return value(key).toInt(); }
    QString text(const char *key) const { return value(key).toString(); }

    // Shortcuts: an empty list means the command's default.
    QList<QKeySequence> shortcutOverride(const QString &commandId) const;
    bool hasShortcutOverride(const QString &commandId) const;
    void setShortcutOverride(const QString &commandId, const QList<QKeySequence> &keys);
    void resetShortcut(const QString &commandId);
    void resetAllShortcuts();

    // Colour overrides for one theme, by role name (see theme::roleName).
    // colorOverride returns an invalid colour when the role is not overridden.
    QColor colorOverride(const QString &themeId, const QString &role) const;
    void setColorOverride(const QString &themeId, const QString &role, const QColor &color);
    void resetColorOverride(const QString &themeId, const QString &role);
    QStringList overriddenColors(const QString &themeId) const;

    // Most recently opened files, newest first. Nothing is recorded while
    // rememberRecent is off, and turning it off clears the list.
    QStringList recentFiles() const;
    void addRecentFile(const QString &path);
    void removeRecentFile(const QString &path);
    void clearRecentFiles();

    // While alive, changed() is held back and then emitted once per distinct
    // key, after all writes: related keys (font family and size) are all in
    // place when listeners react. Nests.
    class ChangeBatch
    {
    public:
        ChangeBatch() { ++Settings::instance().m_batchDepth; }
        ~ChangeBatch() { Settings::instance().endBatch(); }
        Q_DISABLE_COPY(ChangeBatch)
    };

    // For tests: use a separate file.
    void useFile(const QString &path);
    // The file the settings are kept in, and writing it now (QSettings
    // otherwise writes when it sees fit).
    QString fileName() const;
    void sync();

Q_SIGNALS:
    // key is a settings key, or "shortcuts/<id>" for shortcut changes
    // and "colors/<theme>/<role>" for colour overrides.
    void changed(const QString &key);

private:
    Settings();
    void announce(const QString &changedKey);
    void endBatch();
    int m_batchDepth = 0;
    QStringList m_batched;
    // Renames values written by older versions.
    void makePrivate();
    // Turns the old line spacings (multiples of the font's line height) into
    // the new ones (multiples of the font size) the first time either is read.
    // It needs the fonts, so it cannot run when the settings are made.
    void migrateLineSpacing() const;
    mutable bool m_spacingMigrated = false;
    void migrate();
    QSettings *m_store;
};

} // namespace vn
