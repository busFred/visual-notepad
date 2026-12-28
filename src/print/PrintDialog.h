// The Print window: the choices on the left (in the Preferences window's
// style), a live preview of the pages on the right (with its zoom), Save as
// PDF, and Next to the system's print window, which picks the printer.
// A Markdown file's choices are in three tabs (Page and Text, Figures and
// Tables, Code and More), and each print of it is kept with them beside it
// (layouts/PrintRecords.h): the window starts from the last one, and "Printed
// before" lists them. A plain-text file has one page of choices.
// Every change of a choice is a step that Undo and Redo, above the page, go
// back and forth over while the window is open.
// Pictures that stand together (MarkdownSource::groups) have ready-made sets
// of choices at the top of the first tab, a line of their own in the list of
// figures, and can be dragged on the page (PrintDialogGroups.cpp).
#pragma once

#include "layouts/PrintRecords.h"
#include "print/MarkdownPrint.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"

#include <QDialog>
#include <QEvent>
#include <QHash>
#include <QIcon>
#include <QJsonArray>
#include <QEventLoop>
#include <QPointer>
#include <QPrinter>
#include <QTextDocument>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPrintDialog;
class QPushButton;
class QScrollArea;
class QTabWidget;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;

namespace vn::pref {
class Switch;
}

namespace vn::print {

class PagePreview;
class PrintSetCard;

// What is printed: a snapshot of a tab when the window opens.
struct PrintDocument
{
    QString text;
    DocumentInfo info;
    int caretPosition = 0;  // For "Current page"
    int selectionStart = 0; // For "Selection"; empty when start == end
    int selectionEnd = 0;
    int tabSize = 4;
    // A Markdown file prints as the Visual view shows it (MarkdownSource),
    // or as its source text, as the Markdown section of the window says.
    bool markdown = false;
    // A diagram file's language: `markdown` is true, but all of the text is
    // one diagram.
    folding::DiagramLanguage diagram = folding::DiagramLanguage::None;
    // The user agreed to the file's remote pictures (see MarkdownSource::Options).
    bool rareImages = false;
    bool remoteImages = false;
    // Pictures as the user sized them in the Visual view (VisualView::figureScales).
    FigureScales figureScales;
    // The open document `text` is of, for writing a picture's caption back
    // to it from the Figures and Tables tab (null, or read-only, as a View
    // Only tab is: it is not offered, and a caption is for printing only).
    QPointer<QTextDocument> textDocument;
    // Where the addresses of its pictures start, if not the file's folder,
    // and what keeps them there while the window is open (an unpacked pack).
    QString baseDirectory;
    std::shared_ptr<void> baseHolder;
    // An open pack: the folder its records of prints are in now (another once
    // it is saved elsewhere or read again). It holds the document's file,
    // which writes them into the pack once the last tab and this window are
    // closed. Not set: the folder beside the document.
    std::function<QString()> layoutFolder;
    bool readOnly = false;
};

// The reset of one choice of the item chosen in the Figures and Tables tab.
struct ItemReset
{
    std::function<bool(const ItemChoices &)> changed;
    std::function<void(ItemChoices &)> restore;
    std::function<QVariant()> defaultData; // As the control holds it (its data, or on/off)
};

class PrintDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Range { All, CurrentPage, Selection, Custom };

    explicit PrintDialog(const PrintDocument &document, QWidget *parent = nullptr);
    ~PrintDialog() override;

    PageSetup pageSetup() const { return m_setup; }
    // The source the chosen range prints from: the selection's own pages
    // for Range::Selection, else the whole document's.
    const PageSource &source() const;
    Range range() const;
    // Pages (from 0, in source()) to print; empty while a custom range is wrong.
    QList<int> pagesToPrint() const;
    // Page of source() in the preview, from 0.
    int previewPage() const { return m_previewPage; }

    // Writes the chosen pages to a PDF file, first laying out the pages not
    // laid out yet and waiting (a while) for diagrams still being drawn and
    // web pictures still downloading (asking, after a while, whether to go
    // on waiting; false, with no error, if the user cancels then). The file is replaced only once all of it
    // is written: if it could not be, an existing one is kept as it was, and
    // false is returned (and why in *error). Printing or saving remembers
    // the choices (Settings, print/...) for the next time.
    // While it waits the window takes no input and cannot be closed.
    bool writePdf(const QString &fileName, QString *error = nullptr);
    // Sets up a printer and the system print window from the choices: the
    // pages it counts are the selection's when Selection is chosen.
    void prepareSystemPrint(QPrinter &printer, QPrintDialog &dialog) const;
    // Prints to `printer` as the system print window left it: its paper and
    // orientation, its page range (the pages chosen here if it left them as
    // shown: see the .cpp), the page order and, when the printer does not
    // make copies itself, the copies. Waits for diagrams as writePdf does.
    // To a PDF file (Print to file), written as writePdf writes one: never
    // through a link; if it could not be, why in *error.
    bool printWithSystemChoices(QPrinter &printer, QString *error = nullptr);
    // The path Save as PDF suggests: the file's own name with .pdf, beside it.
    QString suggestedPdfPath() const;
    // Save as PDF after the file window: to `chosen` (".pdf" added when it
    // has no suffix). Shows what went wrong; true if it was saved.
    bool saveAsPdfTo(const QString &chosen);
    // For tests: whether the system print window can give Selection back
    // (not on macOS).
    void setSystemWindowGivesSelection(bool gives) { m_systemGivesSelection = gives; }
    // For tests: how long printing waits for web pictures before it asks
    // whether to go on waiting (15 seconds).
    void setDownloadWait(int milliseconds) { m_downloadWait = milliseconds; }
    // For tests: the selection's source (null without a selection).
    const PageSource *selectionSource() const { return m_selectionSource.get(); }

    // While saving or printing waits for diagrams, the window stays open.
    void done(int result) override;

    // The choices shown, and showing others (as the window opens: those a
    // Markdown file was last printed with, else the last used). Showing
    // others is no step by itself: see endStep.
    PrintSettings settings() const;
    void applySettings(const PrintSettings &settings);
    // Whether the document's prints are kept beside it, or in its pack: a
    // Markdown file saved somewhere.
    bool keepsPrints() const;
    // What the window's choices came from ("Printed before"): the file name
    // of a record of a print (PrintRecord::file), the path of a print
    // settings file, or the last choices used (empty).
    QString startedFrom() const { return m_startedFrom; }
    // Starts from a settings file anywhere (Open Settings File…); shows what
    // went wrong and returns false if it cannot be read.
    bool openSettingsFile(const QString &path);

    // The choices are now as the user left them: one step for Undo from how
    // they were after the last one, whatever is different (none if nothing
    // is). `control`: what was changed, for Undo to show again. Every choice
    // in the window calls it. Something that changes the choices as it goes
    // (dragging on the page) calls it once, when it ends (setItemChoices).
    void endStep(QWidget *control = nullptr);
    bool canUndo() const;
    bool canRedo() const;
    // One step back or forth: the choices as they were, and the tab and the
    // figure or table it changed on the screen. Text being typed goes first.
    void undo();
    void redo();
    // The preview's zoom: 0 to fit the page, else 1, 1.5 or 2 (of its size).
    qreal zoom() const;
    void setZoom(qreal zoom);
    void zoomBy(int steps);
    // For tests: the preview's page widget.
    QWidget *previewWidget() const;

    // The Figures and Tables tab: the document's figures and tables as the
    // pages show them (MarkdownSource::items(); their pages once laid out,
    // after previewChanged), and the choices of one, which lay the pages out
    // again (and are kept with the settings: PrintSettings::items).
    QList<MarkdownSource::Item> items() const;
    ItemChoices itemChoices(const QString &id) const;
    // `step`: a step for Undo; else the caller ends it (endStep).
    void setItemChoices(const ItemChoices &choices, bool step = true);
    // Several at once, as one step.
    void setItemsChoices(const QList<ItemChoices> &choices, bool step = true);
    // The document's groups of pictures that stand together
    // (MarkdownSource::groups()); itemChoices() and selectItem() take their
    // ids as well.
    QList<MarkdownSource::Group> groups() const;
    // Takes back all choices of a group (but a caption typed for it) and
    // the places and widths of its pictures: as all groups print.
    void resetGroup(const QString &id);
    // The cards of the ready-made sets show what they would print: all of
    // them (they are made while the window is idle).
    bool setCardsReady() const;
    // The item chosen in the tab's list (its id; empty: none, as when the
    // document has none), and choosing one: the preview goes to its page
    // and, while the tab is shown, outlines it there.
    QString selectedItem() const { return m_selectedItem; }
    void selectItem(const QString &id);
    // For tests: the outline around the chosen item on the page shown, in
    // points on the paper as it lies on that page (nullopt: none shows).
    std::optional<QRectF> itemOutline() const;

Q_SIGNALS:
    // The preview was redrawn for new choices (for tests).
    void previewChanged();
    // Pages were printed or saved: their indices in the order painted (for tests).
    void pagesPrinted(const QList<int> &pages);
    // Pages were printed or saved, but the record of it could not be written.
    void printNotKept(const QString &reason);

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    // Stops printing's wait, to finish with `result` (see m_printWaiting).
    void stopWaiting(int result);

private:
    class Busy;
    class Waiting;
    // A row's reset button (see addReset), as the Preferences window has them:
    // shown while the row's choice is not the default, with the default in
    // its tooltip.
    struct Reset
    {
        QToolButton *button;
        std::function<bool()> changed;
        std::function<QString()> defaultText;
    };
    // The choices: of a plain-text file (or all of the Page and Text tab),
    // and of the other tabs.
    void buildPageOptions(QVBoxLayout *page);
    void buildFiguresOptions(QVBoxLayout *page);
    // The Figures and Tables tab: the list as items() are now (the chosen
    // one kept by id; the preview going to its page when that changes), the
    // chosen one's choices, a change to one of them, and its caption edited
    // (a picture's: asking whether to write it to the document too).
    void updateItemList();
    void fillItemList();
    void followSelectedItem();
    void showItemOptions();
    int selectedIndex() const;
    int selectedGroup() const; // In groups(), if a group is chosen; else -1
    // Groups (PrintDialogGroups.cpp): the choices of one and of a picture in
    // one, and showing them.
    void buildGroupOptions(QVBoxLayout *page);
    void buildPictureOptions(QVBoxLayout *page);
    void showGroupOptions();
    bool groupLettered(int group) const;
    // The picture `item` at another place of its group's (from 0), taken out
    // of it, or back in it (at `place`, if not -1).
    QList<ItemChoices> movedTo(int item, int place) const;
    QList<ItemChoices> takenOut(int item) const;
    QList<ItemChoices> putBack(int item, int place) const;
    // The gap between two pictures side by side moved by `by` (a part of
    // their row's width): one wider, the other narrower.
    QList<ItemChoices> gapMoved(int left, int right, qreal by) const;
    QList<ItemChoices> widened(int item, int percent) const;
    // The preview's page: what the pointer is on, dragging it, the keys, and
    // what is drawn over the page.
    enum class DragKind { None, Picture, Gap, Side };
    struct PageHit
    {
        DragKind kind = DragKind::None; // What pressing here would drag
        int item = -1;
        int right = -1;   // Gap: the picture on its other side
        qreal side = 1;   // Side: 1 the right one, -1 the left one
    };
    struct PageDrag
    {
        PageHit hit;
        QPointF from; // On the content, in points
        QPointF at;
        bool moving = false;
        QList<ItemChoices> choices; // As dropped here
        // What the sketch shows: pictures in their places, one that goes
        // with the pointer, and where a picture alone would go.
        QList<std::pair<int, QRectF>> places;
        QRectF cover;
        bool loose = false;
        QRectF mark;
        QString hint;
        // The page as it would be with `pageOf` (null: only the sketch).
        std::shared_ptr<MarkdownSource> source;
        QImage page;
        QList<ItemChoices> pageOf;
        bool slow = false; // That takes too long here
    };
    PageHit hitAt(const QPointF &content) const;
    bool isInLine(const MarkdownSource::Item &item) const;
    QPointF contentOrigin() const; // Of the page shown, on its paper
    void pagePointer(QEvent::Type type, const QPointF &paper);
    bool pageKey(QKeyEvent *event);
    void dragTo(const QPointF &content);
    void stopDrag();
    void paintOverPage(QPainter &painter);
    // The sets' cards: which is chosen, and their pages, one after the
    // other while the window has nothing else to do.
    void updateSets();
    void setCardsStep();
    PageSetup setupFor(const PrintSettings &settings) const;
    void editItem(const std::function<void(ItemChoices &)> &change);
    void captionEdited();
    enum class CaptionAnswer { Ask, ToFile, ForPrinting };
    CaptionAnswer askAboutCaption();
    // Writes `caption` as the description of picture `index` in the open
    // document (one edit the user can undo), and prints from the document
    // so changed, the item keeping its id and choices. False if the picture
    // is not in the document as it was any more (or the tab is read-only).
    bool writeCaption(int index, const QString &caption, bool keepForPrinting);
    void buildCodeOptions(QVBoxLayout *page);
    // Gives a row a reset button, and returns the row: one call for a new row.
    // `defaultOf` gives the control's default (its data for a list, a bool for
    // a switch) from the app's default choices (defaults()). Clicking it sets
    // the control as by hand, so that the preview follows.
    QWidget *withReset(QWidget *row, QWidget *control, const std::function<QVariant(const PrintSettings &)> &defaultOf);
    // The same for a choice of the chosen item (its default is ItemChoices()'s).
    QWidget *withItemReset(QWidget *row, QWidget *control, const ItemReset &reset);
    // The Other sizes rows: the default is the size that follows the body text.
    QWidget *withSizeReset(QWidget *row, QComboBox *combo, qreal TextSizes::*size);
    // The general form: when the choice `changed`, `restore` goes back to its
    // default, which `defaultText` shows as the control does.
    QToolButton *addReset(QWidget *row, const QString &name, const std::function<bool()> &changed,
                          const std::function<QString()> &defaultText, const std::function<void()> &restore);
    void refreshResets();
    // Undo and Redo: the choices and what they came from, before and after.
    struct State
    {
        PrintSettings settings;
        QString startedFrom;
        PrintSettings started;
    };
    struct Step
    {
        State before;
        State after;
        QPointer<QWidget> control;
    };
    State state() const { return {settings(), m_startedFrom, m_started}; }
    void showStep(const Step &step, const State &state);
    void updateUndo();
    // A caption being typed, not a choice yet: Undo is the field's own.
    bool isTypingCaption() const;
    // The app's default choices, as the window shows them (Restore all defaults).
    const PrintSettings &defaults() const;
    void restoreDefaults();
    MarkdownSource::Item selectedItemInfo() const;
    QWidget *buildPreviewPane();
    PrintRecords records() const
    {
        return PrintRecords(m_document.info.path, m_document.layoutFolder ? m_document.layoutFolder() : QString());
    }
    // An old print settings file of the document is known by its path.
    QString idOf(const PrintRecord &record) const;
    const PrintRecord *chosenRecord() const;
    // The Printed before list for m_records, with m_startedFrom chosen
    // (nothing, if that is a record that is gone).
    void fillPrintedBefore();
    // The records again, if another window or program changed them.
    void refreshRecords();
    void printedBeforeChosen(int index);
    void renameRecord();
    void deleteRecord();
    void startFrom(const PrintSettings &settings, const QString &id);
    // Keeps a print of `pages` pages that worked.
    void keepPrint(const PrintSettings &used, int pages);
    // The choices as the system print window changed them: `chosen` of
    // `source` printed on the paper of `setup`; `asHere`: the pages chosen
    // in this window.
    PrintSettings usedSettings(const PageSetup &setup, const PageSource &source, const QList<int> &pages,
                               QPrinter::PrintRange range, bool asHere) const;
    // The sizes the Other sizes rows show and allow, for Scale the other sizes.
    void updateSizes();
    void choicesChanged();
    void saveSettings() const;
    // Lays the pages out again for the current choices and redraws: as many
    // as are ready at once, the rest a part at a time (layOutStep).
    void refresh();
    // Lays out more of the pages, for about `milliseconds`; true when all are.
    bool layOutSome(int milliseconds);
    // Lays out the rest of the pages now (the selection's and the whole
    // document's), between the window's events (busy meanwhile), and
    // updates the pages to print. False if the window was deleted meanwhile.
    bool finishLayout();
    void layOutStep();
    // All the pages the choices need are laid out.
    bool laidOut() const;
    // The pages to print, the page label, the buttons and the note under the
    // preview, for the pages laid out so far; `redraw`: the preview too.
    void updatePages(bool redraw);
    void updatePreview(bool redraw);
    void updateStatus();
    void updateButtons();
    void showPage(int page);
    void stepPage(int delta);
    // printWithSystemChoices to a PDF file: `pages` of `source`, in order.
    bool printToPdfFile(const QPrinter &printer, const PageSetup &setup, const PageSource &source,
                        const QList<int> &pages, QString *error, const std::function<bool(int)> &ready) const;
    void saveAsPdf();
    void next();
    std::unique_ptr<PageSource> makeSource(const QString &text, int firstLineNumber) const;
    // The sources again, for a change between rendered and source text.
    void makeSources();
    PlainTextSource::Options textOptions(int firstLineNumber) const;
    // A Markdown file printed as the Visual view shows it.
    bool printsRendered() const;
    MarkdownSource::Options markdownOptions() const;
    MarkdownSource::Options markdownOptions(const PrintSettings &settings, const PageSetup &page) const;
    // The selection's: its figures and tables as the whole document's
    // (MarkdownSource::Options::documentItems).
    MarkdownSource::Options selectionOptions() const;
    // Keeps an item's choices under its id (they may have been found under
    // another: see MarkdownSource::choicesFor).
    void storeItemChoices(const ItemChoices &choices);
    QJsonArray withChoices(const QJsonArray &items, const ItemChoices &choices) const;
    // Sets a source's options from the choices, and starts laying it out for
    // `content` (see PageSource::beginPaginate).
    void beginPaginate(PageSource &source, int firstLine, const QSizeF &content) const;
    // Shows the sections and tabs that apply to the choices.
    void updateSections();
    // The preview pane goes with the tab shown.
    void tabChanged(int index);
    // Lays all of `source` out for `content`, a part at a time, and waits
    // for its diagrams still being drawn and its web pictures still
    // downloading, laying it out again as they come, so that they print;
    // after m_downloadWait it asks whether to go on waiting for the
    // pictures. Meanwhile the window takes no input but Cancel: Cancel, or
    // closing it, ends the wait (Cancelled) and closes it after. Gone if
    // the window was deleted meanwhile (by its parent): then nothing of it
    // may be touched.
    enum class Wait { Ready, Cancelled, Gone };
    Wait layOutForPrinting(PageSource &source, const QSizeF &content);
    // Waits as layOutForPrinting does until page `page` of `source` can be
    // painted as laid out (MarkdownSource::pageWaits); and for printPages,
    // that wait for each page it asks about (the window's events handled
    // first: Cancel works between pages), the first not Ready in `result`.
    // `waiting` is held while the pages are painted.
    Wait waitToPaint(const PageSource &source, int page, Waiting &waiting);
    std::function<bool(int)> paintWhenReady(const PageSource &source, Waiting &waiting, Wait *result);
    enum class Answer { KeepWaiting, PrintWithout, Cancel, Gone };
    Answer askAboutDownloads(const QList<QUrl> &loading, qint64 waited);
    int firstLineOf(const PageSource &source) const;
    // The caret's page in `source` as it is laid out now.
    int caretPage(const PageSource &source) const;
    void setBusy(bool busy);

    PrintDocument m_document;
    PageSetup m_setup;
    std::unique_ptr<PageSource> m_source;          // Whole document
    std::unique_ptr<PageSource> m_selectionSource; // Selection, if any
    int m_selectionFirstLine = 1;
    QString m_baseDirectory; // Of a Markdown file's pictures
    int m_previewPage = 0;
    QList<int> m_pages;
    bool m_busy = false;
    bool m_cancelled = false; // The last print was cancelled while it waited
    // Printing waits for diagrams or pictures (layOutForPrinting): Cancel and
    // closing the window stop the wait (m_stopWaiting), and then close it
    // with m_doneAfterWait.
    bool m_printWaiting = false;
    bool m_stopWaiting = false;
    int m_doneAfterWait = QDialog::Rejected;
    QPointer<QEventLoop> m_waitLoop;
    // The page in the preview waits for a diagram drawn again (pageWaits):
    // it is drawn again when one comes in.
    bool m_previewWaits = false;
    int m_downloadWait = 15000;
    QTimer *m_layoutTimer = nullptr;
    // The selection's text for printing rendered (MarkdownSource::selectionText),
    // made when first needed.
    QString m_selectionText;
    int m_selectionAdded = -1;
    bool m_selectionMade = false;
    // The whole document's items for the selection, and the front matter
    // choice they were read with (made when first needed).
    mutable std::optional<QList<MarkdownSource::DocumentItem>> m_documentItems;
    mutable FrontMatter m_documentItemsFrontMatter = FrontMatter::Visual;
    mutable std::optional<std::uint8_t> m_algorithmStyle; // Of the document's front matter.
#ifdef Q_OS_MACOS
    bool m_systemGivesSelection = false;
#else
    bool m_systemGivesSelection = true;
#endif

    // What the window started from (startedFrom), and its choices as the
    // window showed them.
    QString m_startedFrom;
    PrintSettings m_started;
    QList<PrintRecord> m_records;
    // The steps, the first m_done of them done (the others undone), and the
    // choices after them.
    QList<Step> m_steps;
    qsizetype m_done = 0;
    State m_state;
    QPointer<QWidget> m_typing; // Typed into: its changes are one step
    // The items' choices shown (PrintSettings::items).
    QJsonArray m_items;
    // While printing on the system window's paper: its page and the least
    // margins its printer can print in, for the layout (markdownOptions).
    std::optional<PageSetup> m_printing;
    QMarginsF m_printerMargins;
    bool m_applying = false;

    QTabWidget *m_tabs = nullptr; // Markdown files only
    QWidget *m_previewPane = nullptr;
    QScrollArea *m_previewScroll = nullptr;
    PagePreview *m_preview = nullptr;
    QComboBox *m_zoom = nullptr;
    QToolButton *m_zoomOut = nullptr;
    QToolButton *m_zoomIn = nullptr;
    QLabel *m_pageLabel = nullptr;
    QLabel *m_status = nullptr; // Under the preview: pages being laid out, pictures downloading
    QToolButton *m_previous = nullptr;
    QToolButton *m_next = nullptr;
    QComboBox *m_range = nullptr;
    QWidget *m_customRow = nullptr;
    QLineEdit *m_custom = nullptr;
    QLabel *m_customError = nullptr;
    QComboBox *m_paper = nullptr;
    QComboBox *m_orientation = nullptr;
    QComboBox *m_margins = nullptr;
    QComboBox *m_header = nullptr;
    QComboBox *m_footer = nullptr;
    QWidget *m_textSection = nullptr;
    pref::Switch *m_lineNumbers = nullptr;
    pref::Switch *m_wrap = nullptr;
    QComboBox *m_fontSize = nullptr;
    QWidget *m_savedSection = nullptr;
    QComboBox *m_printedBefore = nullptr;
    QPushButton *m_renameButton = nullptr;
    QPushButton *m_deleteButton = nullptr;
    QPushButton *m_undoButton = nullptr;
    QPushButton *m_redoButton = nullptr;
    QComboBox *m_markdownMode = nullptr;
    QWidget *m_renderedRows = nullptr; // Columns and links
    QComboBox *m_columns = nullptr;
    QComboBox *m_linkAddresses = nullptr;
    // Figures and tables (the Page and Text tab's section).
    QWidget *m_figuresSection = nullptr;
    pref::Switch *m_numberFigures = nullptr;
    QComboBox *m_captions = nullptr;
    pref::Switch *m_mentionMoved = nullptr;
    pref::Switch *m_wrapNarrow = nullptr;
    // Text size.
    QWidget *m_sizesSection = nullptr;
    QComboBox *m_bodySize = nullptr;
    pref::Switch *m_scaleSizes = nullptr;
    pref::Switch *m_fitPages = nullptr;
    pref::Switch *m_justifyText = nullptr;
    QToolButton *m_otherSizesButton = nullptr;
    QWidget *m_otherSizes = nullptr;
    struct SizeRow
    {
        qreal TextSizes::*size;
        QComboBox *combo;
    };
    QList<SizeRow> m_sizeRows; // Heading 1 ... Header and footer (not the smallest table text)
    QComboBox *m_smallestTable = nullptr;
    // Code and More.
    QComboBox *m_codeLines = nullptr;
    pref::Switch *m_codeLineNumbers = nullptr;
    QComboBox *m_codeColors = nullptr;
    pref::Switch *m_codeShading = nullptr;
    pref::Switch *m_numberEquations = nullptr;
    QComboBox *m_wideEquations = nullptr;
    pref::Switch *m_breakBeforeHeading = nullptr;
    pref::Switch *m_breakAtRules = nullptr;
    pref::Switch *m_avoidSingleLines = nullptr;
    QComboBox *m_footnotes = nullptr;
    QComboBox *m_frontMatter = nullptr;
    QComboBox *m_taskBoxes = nullptr;
    // Figures and Tables.
    QTreeWidget *m_itemList = nullptr;
    QList<QTreeWidgetItem *> m_itemRows; // In the list, by item
    QWidget *m_groupSection = nullptr;
    QPushButton *m_resetGroup = nullptr;
    QComboBox *m_groupLayout = nullptr;
    QComboBox *m_groupPerRow = nullptr;
    pref::Switch *m_groupSameHeight = nullptr;
    QComboBox *m_groupSpace = nullptr;
    pref::Switch *m_groupLetters = nullptr;
    QWidget *m_pictureSection = nullptr; // A picture of a group
    pref::Switch *m_pictureInGroup = nullptr;
    QWidget *m_picturePlaceRow = nullptr;
    QComboBox *m_picturePlace = nullptr;
    QLabel *m_pictureNote = nullptr;
    QWidget *m_numberRow = nullptr;
    QWidget *m_whereRow = nullptr;
    QWidget *m_aroundRow = nullptr;
    QWidget *m_alignRow = nullptr;
    // The ready-made sets, and what each card shows (or would, once made).
    QWidget *m_setsSection = nullptr;
    QWidget *m_togetherRow = nullptr;
    QComboBox *m_together = nullptr;
    struct SetCard
    {
        PrintSetCard *card = nullptr;
        MarkdownSource::Options options;
        PageSetup page;
        bool wanted = false;   // They are not on the card yet
        bool about = false;    // Made while a diagram or picture was not in yet
    };
    QList<SetCard> m_setCards;
    QTimer *m_setsTimer = nullptr;
    int m_setMaking = -1; // The card being made...
    std::unique_ptr<MarkdownSource> m_setSource; // ... from this,
    QList<QImage> m_setPages; // ... its small pages so far
    std::optional<PageDrag> m_drag;
    bool m_dragCancelled = false; // Until the button is let go
    bool m_pageKeyChanged = false; // Choices changed by a key held down
    QLabel *m_noItems = nullptr;
    QWidget *m_captionSection = nullptr;
    QLineEdit *m_itemCaption = nullptr;
    QLabel *m_captionNote = nullptr;
    QComboBox *m_itemNumber = nullptr;
    QWidget *m_placeSection = nullptr; // Figures
    QComboBox *m_itemWidth = nullptr;
    QComboBox *m_itemWhere = nullptr;
    QComboBox *m_itemAround = nullptr;
    QComboBox *m_itemAlign = nullptr;
    QLabel *m_alignNote = nullptr;
    QWidget *m_diagramSection = nullptr;
    QComboBox *m_itemColours = nullptr;
    QWidget *m_fitSection = nullptr; // Tables
    QComboBox *m_tableFit = nullptr;
    pref::Switch *m_tableGrow = nullptr;
    QComboBox *m_tableLimit = nullptr;
    QComboBox *m_tableSmallest = nullptr;
    QWidget *m_tableLayoutSection = nullptr;
    QComboBox *m_tableAlign = nullptr;
    QComboBox *m_tableColumns = nullptr;
    pref::Switch *m_tableRepeat = nullptr;
    QString m_selectedItem;
    QString m_shownItem;      // Whose choices the options show
    int m_followedPage = -1;  // The chosen item's page the preview last went to
    bool m_showingItem = false;
    bool m_editingCaption = false;
    CaptionAnswer m_captionAnswer = CaptionAnswer::Ask; // "Don't ask again"
    QHash<QString, QIcon> m_itemIcons;
    QWidget *m_frame = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QPushButton *m_pdfButton = nullptr;
    QPushButton *m_restoreButton = nullptr;
    QList<Reset> m_resets;
    mutable std::optional<PrintSettings> m_defaults;
    QPushButton *m_nextButton = nullptr;
};

} // namespace vn::print
