// A tab showing an open file: the source view and, for Markdown and diagram
// files, the visual view.
#pragma once

#include "Encodings.h"
#include "TextFile.h"
#include "editor/Indentation.h"
#include "editor/TextView.h"
#include "layouts/ReadingLayouts.h"
#include "markdown/ReadFlow.h"

#include <QByteArray>
#include <QFont>
#include <QJsonObject>
#include <QString>
#include <QWidget>

#include <functional>
#include <memory>
#include <utility>

class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QSplitter;
class QTimer;
class QTextDocument;

namespace vn {

class FindBar;
class TextView;
class VisualView;
struct ItemRequest;

// A view onto a TextFile: the source view and, for Markdown, the visual
// view, with the per-tab state (view mode, read-only lock, zoom, split,
// carets and scroll). Several tabs, in any windows, can show one file; edits,
// modified state, encoding, language and indentation are the file's and so
// shared by all of them.
class DocumentTab : public QWidget
{
    Q_OBJECT

public:
    using LineEnding = TextFile::LineEnding;
    // A canonical name from encoding:: (Encodings.h). The UTF-16 variants are
    // always written with a BOM.
    using Encoding = TextFile::Encoding;
    // How a Markdown document is shown.
    enum class ViewMode { Source, SourceVisual, Visual };

    // A tab on a new untitled file.
    explicit DocumentTab(QWidget *parent = nullptr);
    // A tab on `file`, which may already be shown by other tabs.
    explicit DocumentTab(std::shared_ptr<TextFile> file, QWidget *parent = nullptr);
    ~DocumentTab() override;

    // The shared file this tab shows.
    TextFile *file() const { return m_file.get(); }
    std::shared_ptr<TextFile> sharedFile() const { return m_file; }
    // A second tab on the same file, with this tab's view mode and zooms; the
    // caller places it (MainWindow::adoptTab / receiveTab).
    DocumentTab *openAnotherView(QWidget *parent = nullptr) const;
    // The tab is going away (its deletion is pending): it no longer counts
    // as a view of its file, e.g. for "is this the last tab" checks.
    void setClosing();
    // See TextFile::takeCellText(), which asks every tab of the file.
    void takeCellText();
    // Other tabs showing this tab's file.
    QList<DocumentTab *> otherViews() const;

    // A restored tab whose file is not read yet (TextFile::createDeferred):
    // `entry` is what the session stored of it, kept as it was until the tab
    // is loaded, and `afterLoad` puts its view state back then.
    void setDeferred(const QJsonObject &entry, std::function<void(DocumentTab *)> afterLoad);
    // Not loaded since the restore: it was never shown, nor was its text
    // needed.
    bool isDeferred() const { return m_deferred; }
    const QJsonObject &sessionEntry() const { return m_sessionEntry; }
    // Reads the file if that is still to do and restores the view state; a
    // group calls it when the tab becomes its current one. False if the file
    // could not be read.
    bool ensureLoaded();

    // Returns false and sets errorString() on failure.
    bool load(const QString &path);
    bool save(const QString &path);
    // Restores unsaved content saved by hot exit: the tab keeps `path` (empty
    // for untitled), shows `content` and is marked modified.
    void loadBackup(const QString &path, const QString &content, const Encoding &encoding, LineEnding lineEnding,
                    const QString &packFolder = QString());

    QString path() const { return m_file->path(); }
    QString displayName() const { return m_file->displayName(); }
    QString errorString() const { return m_file->errorString(); }
    bool isModified() const { return m_file->isModified(); }
    bool isMarkdown() const { return m_file->isMarkdown(); }
    // Markdown or a diagram file: it has the view modes.
    bool hasVisualView() const { return m_file->hasVisualView(); }
    QString languageName() const { return m_file->languageName(); }
    LineEnding lineEnding() const { return m_file->lineEnding(); }
    // Changing the line ending or encoding marks the document modified so the
    // next save rewrites the file.
    void setLineEnding(LineEnding lineEnding) { m_file->setLineEnding(lineEnding); }
    Encoding encoding() const { return m_file->encoding(); }
    QString encodingName() const { return encoding::label(m_file->encoding()); }
    void setEncoding(const Encoding &encoding) { m_file->setEncoding(encoding); }
    // Re-reads the file from disk with the given encoding. Fails (and sets
    // errorString()) for untitled or modified documents.
    bool reopenWithEncoding(const Encoding &encoding) { return m_file->reopenWithEncoding(encoding); }
    // Syntax definition name as KSyntaxHighlighting knows it; empty for plain
    // text. An override lasts until the file is saved under a new name.
    QString definitionName() const { return m_file->definitionName(); }
    void setLanguage(const QString &definitionName) { m_file->setLanguage(definitionName); }
    bool languageOverridden() const { return m_file->languageOverridden(); }
    QString text() const { return m_file->text(); }

    // Indentation of this file: detected from the content when it arrives
    // (if the detectIndentation setting is on), else the tab width / spaces
    // settings. setIndentation overrides both until the file is closed.
    indentation::Settings indentation() const { return m_file->indentation(); }
    bool indentationOverridden() const { return m_file->indentationOverridden(); }
    void setIndentation(const indentation::Settings &indentation) { m_file->setIndentation(indentation); }
    // Guesses from the content once, whatever the setting, and drops the
    // override.
    void detectIndentation() { m_file->detectIndentation(); }
    // Rewrites the indentation as one undoable edit and uses the target
    // style from now on. Does nothing when read-only.
    void convertIndentation(bool toSpaces);

    ViewMode viewMode() const { return m_viewMode; }
    void setViewMode(ViewMode mode);
    // The Visual Editor's lock: locked, it is View Only. The tab keeps it
    // while in the other modes. Beside the source (Source / Visual) the
    // visual view is always a read-only preview, whatever this says.
    bool isVisualLocked() const { return m_visualLocked; }
    void setVisualLocked(bool locked);
    // Whether the source view is shown (always for a file that has no visual view).
    bool showsSource() const;
    // The lines (first, last) the source view has on screen, or (-1, -1).
    std::pair<int, int> visibleSourceLines() const;

    QTextDocument *document() const { return m_doc; }
    // The view that has (or last had) focus; for plain text the source view.
    TextView *editor() const;
    TextView *sourceView() const { return m_editor; }
    VisualView *visualView() const { return m_visual; }
    // Where the visual view sends the pictures, diagrams, tables and
    // equations asked for on their own (VisualView::setItemHandler): the
    // main window holding the tab sets it.
    void setItemHandler(std::function<bool(const ItemRequest &)> handler);
    bool isReadOnly() const;
    void goToLine(int line);
    // Created on first use.
    FindBar *findBar() const;
    void showFind(bool replace);
    void showGoToLine();
    // Zoom is per tab and per half: the source and the visual view each have
    // their own. In a split the half last clicked or focused (editor()) is
    // the one these act on, and wears an accent line; with one view shown it
    // is that view. A new tab starts at the "default zoom" setting.
    static constexpr int minZoom = 30;
    static constexpr int maxZoom = 500;
    static constexpr int zoomStep = 5;
    int zoom() const;
    int zoom(const TextView *view) const;
    void setZoom(int percent);
    // Moves the half in use by whole steps, or back to the default for 0.
    void zoomBy(int steps);
    void resetZoom();
    // Both the source and the visual view are on screen.
    bool showsBothHalves() const;
    // The visual half is the one in use.
    bool zoomsVisual() const;
    // Rewrites a Markdown document in canonical form as one undoable edit.
    void formatDocument();

    // Columns: the view switch (Scroll | Columns) of the status bar. A tab
    // chooses for itself: it opens in Scroll, and the session keeps what it
    // chose (Session.cpp). They show in Source (TextView::setColumnsShown)
    // and in the Visual Editor (VisualView::setReadMode), and the text edits
    // in them in both; locking the Visual Editor (View Only) is another
    // matter, and neither changes the other. Where they cannot (Source /
    // Visual) the tab shows Scroll, keeping the same line at the top and the
    // caret at its start, and keeps the wish: columns come back, from the
    // caret's line, where they can again. The Columns popup sets the number
    // of columns, their width and what happens when the caret passes the last
    // one, for this tab too; Preferences give where a new tab starts.
    // Columns show if wished (not in Source / Visual, where the switch is greyed).
    bool canShowColumns() const;
    bool wantsColumns() const { return m_wantsColumns; }
    // Whether a tab opened in View Only starts in columns (Preferences > Read mode).
    static bool startsInColumns();
    void setColumns(bool on);
    // Columns show (in Source or the Visual Editor).
    bool showsColumns() const { return m_columnsView != nullptr; }
    // Columns show in the Visual Editor, locked or not.
    bool isReadMode() const;
    // The source lines on screen in columns (0-based, both included), or
    // (-1, -1) (also before a large document's first parse).
    std::pair<int, int> readLineRange() const;
    // The count and width to use when there is room. A count of 0 awaits the first layout.
    int readColumns() const { return m_readColumns; }
    int readChars() const { return m_readChars; }
    int columnsShownCount() const;
    int columnsFit() const;
    // Shown and maximum characters per column at the shown count.
    std::pair<int, int> columnsChars() const;
    void setReadColumns(int columns);
    void setReadChars(int chars);
    // What the view does when the caret goes past the last column.
    md::CaretMove caretMove() const { return m_caretMove; }
    void setCaretMove(md::CaretMove move);
    // The reading layout in use: the picture sizes shown are those of the
    // number of columns on screen (0: Scroll), or of a layout the user named.
    // A named one is in use until they choose another, another number of
    // columns, or Scroll; the width set meanwhile is kept in it.
    LayoutView layoutView() const;
    QString layoutName() const { return m_layoutName; }
    // Shows a layout: Scroll or columns, and for a named one their number and
    // width as it has them. False if there is no such named one.
    bool useLayout(const LayoutView &view);
    // Whether layouts apply: the document is shown rendered.
    bool canUseLayouts() const;
    // Keeps what is shown as a layout of this name, which is then in use.
    bool saveLayoutAs(const QString &name);
    // The choices as the popup and Preferences name them, with the value the
    // preference has for each.
    struct CaretMoveChoice
    {
        md::CaretMove move;
        QString key;
        QString text;
    };
    static QList<CaretMoveChoice> caretMoveChoices();

Q_SIGNALS:
    void linkActivated(const QString &url);
    // Something to say in the status bar for a moment (VisualView::notice).
    void notice(const QString &text);
    void filesDropped(const QStringList &files);
    void viewModeChanged();
    // The zoom of the half in use changed, or another half came into use.
    void zoomChanged();
    void modificationChanged(bool modified);
    void cursorPositionChanged();
    void textChanged();
    // Text was typed in a table's cell box (VisualView::cellTyped).
    void cellTyped();
    // Encoding, line ending or language changed.
    void formatChanged();
    // Tab size or spaces/tabs changed.
    void indentationChanged();
    // Columns came or went (or could be shown or not), or their screen changed.
    void readStateChanged();
    // The file's name or its deleted / changed-on-disk state changed.
    void titleChanged();
    void saveFailed(bool automatic);
    // The reading layouts cannot be written beside the document (said once,
    // by one of its tabs).
    void layoutsNotSaved(const QString &reason);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void onDefinitionChanged();
    void updatePlainTextColor();
    void resetCarets();
    // Around a reload: see TextView::reloadStarting().
    void reloadStarting(bool appends);
    TextView *leadingHalf() const;
    TextView *m_lastScrolled = nullptr; // Of the two halves, by the user.
    void reloaded(bool grew);
    // The visual view's read-only state for the mode and the lock.
    bool visualReadOnly() const;
    void placeOverlays();
    void applySettings();
    void applyDiagnostics();
    void applyViewSettings(TextView *view);
    void onSettingChanged(const QString &changedKey);
    void onStyleChanged(TextView *view);
    void forEachView(const std::function<void(TextView *)> &apply);
    QFont zoomedEditorFont(const TextView *view) const;
    int &zoomOf(const TextView *view);
    void updateAccent();
    QWidget *createGoToLine();
    void ensureVisualView();
    // Starts the formula worker if the document has math, so the first
    // formula shown does not wait for it (see math::prepareWorker).
    void prepareMathWorker();
    void updateViews();
    void syncScroll(TextView *from, TextView *to);
    // Shows from's selection in the other half of a split (see mirrorCursorsFrom).
    void mirrorSelection(TextView *from, TextView *to);
    void setActiveView(TextView *view);
    void applyMarkdownState();
    void setLayoutName(const QString &name);
    // Follows the layouts: another tab, or another program, may have renamed
    // or removed the one in use.
    void watchLayouts();
    // "As many as fit" (a count of 0) becomes the count that fits, once, at
    // the first columns layout shown; the count then stays.
    void resolveReadColumns();
    // Columns follow the wish, the mode and the lock; switched: the user
    // asked for them (or for Scroll) just now.
    void updateColumns(bool switched = false);
    // Shows the bar about LaTeX algorithms outside code blocks where the
    // text can be edited and has any (see BareAlgorithms).
    void updateAlgorithmBar();
    void makeAlgorithmBar();
    void putAlgorithmsInCodeBlocks();
    // Gives the Visual view the preferred Scroll width, if this is View Only.
    void applyScrollChars();

    std::shared_ptr<TextFile> m_file;
    QTextDocument *m_doc;
    TextView *m_editor; // Source view.
    VisualView *m_visual = nullptr;
    QSplitter *m_splitter;
    // The bar above the views about algorithms outside code blocks.
    QFrame *m_algorithmBar = nullptr;
    QLabel *m_algorithmText = nullptr;
    QPushButton *m_algorithmButton = nullptr;
    bool m_watchesAlgorithms = false;
    TextView *m_active = nullptr;
    bool m_syncingScroll = false;
    bool m_plainDefinition = false; // The file's text has no syntax definition.
    bool m_mirroringSelection = false;
    FindBar *m_findBar = nullptr;
    QWidget *m_goToLine = nullptr;
    QLineEdit *m_goToLineEdit = nullptr;
    int m_sourceZoom = 100;
    int m_visualZoom = 100;
    // The 2 px lines along the bottom of each half; the one of the half in
    // use shows in a split.
    QWidget *m_sourceAccent;
    QWidget *m_visualAccent = nullptr;
    // Font, zoom and view settings changed while hidden; applied on show.
    bool m_settingsStale = false;
    bool m_deferred = false;
    QJsonObject m_sessionEntry;
    std::function<void(DocumentTab *)> m_afterLoad;
    std::function<bool(const ItemRequest &)> m_itemHandler;
    // The source half's font, to skip a font change that is already applied.
    QFont m_appliedFont;
    ViewMode m_viewMode = ViewMode::Source;
    // Whether the Visual Editor is locked (View Only).
    bool m_visualLocked = false;
    int m_readColumns = 0;
    int m_readChars = 75;
    md::CaretMove m_caretMove = md::CaretMove::Column;
    bool m_wantsColumns = false;
    QString m_layoutName; // The named layout in use, if one is.
    // The view showing columns, if any.
    TextView *m_columnsView = nullptr;
    // Whether columns could show, as the status bar last heard.
    bool m_couldShowColumns = true;
};

} // namespace vn
