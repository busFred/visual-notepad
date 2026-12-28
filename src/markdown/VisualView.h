// The hybrid Markdown editor: every top-level block is shown rendered, and
// typing goes into rendered text as in a word processor (see keyPressEvent).
// A double click (or an edit rendered text cannot take) opens the block as
// its source until the caret leaves it, Esc or a click on blank space.
// Locked (read-only) shows everything rendered.
#pragma once

#include "../editor/ReadControls.h"
#include "../editor/TextView.h"
#include "../layouts/ReadingLayouts.h"
#include "BlockRenderer.h"
#include "Folding.h"
#include "ImageViewer.h"
#include "ReadFlow.h"
#include "TableCellEditor.h"

#include <QCache>
#include <QCursor>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTextCursor>

#include <climits>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

class QAbstractButton;
class QDialog;
class QFrame;
class QHBoxLayout;
class QLabel;
class QMenu;

namespace vn {

// A picture, diagram, table or equation of a document to show on its own,
// in its viewer (ImageViewer, BlockViewer): see VisualView::setItemHandler.
// What ItemRequest::refresh found.
struct ItemRefresh
{
    enum class Status {
        // The viewer shows the item as it is now, at firstLine to lastLine.
        Shown,
        // No such item is there any more; the viewer is left as it was.
        Gone,
        // Something there is still being drawn or read on a worker (a
        // diagram, a remote picture): the viewer is left as it was, and
        // DiagramNotifier::ready or RemoteImages::ready says when to ask
        // again. (Diagrams are never drawn on the GUI thread for a viewer.)
        Pending,
    };
    Status status = Status::Gone;
    int firstLine = 0;
    int lastLine = 0;
    // Shown: which picture it is now (ItemRequest::picture), which changes
    // when its file or address was changed in the source.
    QString picture;
    // Pending: what to hold while waiting, so that what is drawn for the
    // viewer is not called off as unwanted (RenderedBlock::diagramWanted).
    std::shared_ptr<void> wanted;
};

struct ItemRequest
{
    enum class Kind { Figure, Diagram, Table, Equation };
    Kind kind = Kind::Figure;
    // The source lines (0-based, both included) of the block it is in, or of
    // the blocks of a set of pictures.
    int firstLine = 0;
    int lastLine = 0;
    // Which picture of the block: its file or address; empty for a block's
    // own picture (a diagram or an equation), a table and a set.
    QString picture;
    // A set of pictures (read mode's moved pictures), and the one to show.
    bool set = false;
    int index = 0;
    // Makes the viewer showing it, as a window of `parent`'s when there is
    // one (an ImageViewer or a BlockViewer).
    std::function<QDialog *(QWidget *parent)> make;
    // Shows the item again in `viewer` (one make() made) from the document
    // as it is now, its block or set at lines `firstLine` to `lastLine`
    // (where it was last), the picture `picture` (as `picture` above, as it
    // was last). See ItemRefresh.
    std::function<ItemRefresh(QDialog *viewer, const QString &picture, int firstLine, int lastLine)> refresh;
};

class MarkdownModel;
class TableCellEditor;
class CodeBar;
class FigureBar;
class TableToolbar;

// Map between a Rich block's rendered text and its Markdown source by
// matching characters in order (Markdown syntax that is not rendered is
// skipped). sourceOffsetFor: the source offset just after the rendered prefix;
// renderedOffsetFor: the inverse, the number of rendered characters that
// precede a source offset. For any prefix length k,
// renderedOffsetFor(rendered, source, sourceOffsetFor(rendered.left(k), source)) == k.
int sourceOffsetFor(const QString &renderedPrefix, const QString &source);
int renderedOffsetFor(const QString &rendered, const QString &source, int sourceOffset);
// Where a caret placed before rendered character k (after k characters)
// goes in the source: after the source of character k - 1, so typing there
// takes its formatting (a word processor's rule); at the start of the block
// or of a line of it, before the source of character k (after list markers).
int caretSourceOffset(const QString &rendered, const QString &source, int k);

class VisualView : public TextView
{
    Q_OBJECT

public:
    VisualView(MarkdownModel *model, QWidget *parent = nullptr);
    ~VisualView() override;

    void setBaseDirectory(const QString &directory);
    void setHighlightActiveBlock(bool on);
    // The document's reading layouts, shared by its views (TextFile's): the
    // sizes figures have here are those of the layout in use, by the number
    // of columns shown (0: Scroll) or, if it is not empty, by the name of one
    // the user chose. A view given none has layouts of its own, in memory.
    void setReadingLayouts(ReadingLayouts *layouts);
    void setLayoutName(const QString &name);
    LayoutView layoutView() const;
    // What the user made of figures here, for printing them so.
    FigureScales figureScales();
    // Blocks currently shown as source (opened, and the view has the focus).
    int expandedBlockCount() const { return int(m_expandedBlocks.size()); }
    // Whether the blocks holding the carets are open as source (they show
    // so while the view has the focus).
    bool isBlockOpen() const { return m_sourceOpen; }
    // Opens the blocks holding the carets as source, as a double click does;
    // closing shows everything rendered again (as Esc does).
    void openBlockAtCaret();
    void closeBlocks();
    // Puts the text typed so far in the box over a table's cell into the
    // document; the box stays. Nothing happens if nothing was typed.
    void takeCellText();
    // Where a picture, diagram, table or equation the user asks to see on its
    // own goes (a tab beside the document); true if it took it. Without one,
    // or when it declines, it opens in a window of its own over this one's.
    void setItemHandler(std::function<bool(const ItemRequest &)> handler) { m_itemHandler = std::move(handler); }
    // For tests: renders kept in hand besides the cache.
    int memoizedRenderCount() const { return int(m_renders.size()); }
    // For tests: whether a diagram is still being drawn; its picture, when it
    // comes, repaints the whole view.
    bool hasPendingDiagrams() const { return !m_pendingKeys.isEmpty(); }
    // For tests: whether any math formula in this view is still waiting for
    // the math worker, and a helper that waits until math settles.
    bool hasPendingMath() const { return !m_pendingMathToRenderKeys.isEmpty(); }
    bool waitForMath(int timeoutMs = 30'000);
    // For tests: blocks (and parts of blocks) rendered so far.
    int renderCount() const { return m_renderCount; }
    int reflowCount() const { return m_reflowCount; }
    // For tests: whether the order of the kept renders names each of them
    // once (twice, and dropping one by the order meets it already gone).
    bool renderOrderIsSound() const;
    // For tests: the rendered text of the row showing a line (null for
    // source rows).
    QString renderedTextAt(int line);
    // For tests: the figures of the row showing a line, relative to the row's top-left.
    std::vector<RenderedBlock::Figure> figuresAtLine(int line);
    // For tests: off, long lists render whole as short ones do (see itemRows).
    static void setItemRowsEnabled(bool on);
    // For tests: off, an edit builds all the rows again, as it did before
    // they were patched (see patchRows).
    void setRowPatching(bool on) { m_patchRows = on; }
    // For tests: the rows built again from nothing, as they are after any
    // other change than an edit.
    void rebuildRowsFully()
    {
        m_rowsStale = true;
        rebuildRows();
    }
    // For tests: every row and what the rows hold (spans, item lists, lines
    // to rows) as text, to compare a patched build with a whole one.
    QString rowsDigest();
    // For tests: whether the last edit patched the rows.
    bool lastEditPatchedRows() const { return m_rowsPatched; }
    // For tests: the marker drawn for the long list's item that starts on
    // `line` ("12." or a bullet), or null if none is (not such an item, a
    // list of tasks).
    QString itemMarkerAt(int line);
    // A new table stays rendered, with its first header's box open (its
    // text selected, to type over), as a word processor does.
    void insertTable(int rows, int cols) override;
    // Collapsing. A table, figure, equation or code block shows as a chip
    // (RenderedBlock::createChip), a Markdown section as its heading with a
    // hint of what is hidden under it. Which are collapsed is kept for this
    // view only, in memory, as cursors on the first lines, so that it follows
    // edits; a fold whose block is gone (or is not of its kind any more) is
    // dropped.
    using FoldKind = folding::FoldKind;
    // (First line, kind) of every fold, to give another view of the document.
    using FoldState = std::vector<std::pair<int, FoldKind>>;
    FoldState foldState() const;
    // (`sections`: it says of foldable sections too which are closed, see
    // knowsSections; else they start as the source says.)
    void setFoldState(const FoldState &state, bool sections = true);
    // Whether the document's foldable sections were met: they start open or
    // closed as the source says when the view first shows them.
    bool knowsSections() const { return m_sectionsGeneration >= 0; }
    // Collapses every table, figure, equation and code block (not sections).
    void collapseAllBlocks();
    // Opens every collapsed block and section.
    void expandAll();
    // Collapses (or opens) the block, or the section under the heading, that
    // starts on `line`; false if there is none, or it is not collapsible.
    bool setFolded(int line, bool folded);
    bool isFolded(int line) const;
    int foldCount() const { return int(m_folds.size()); }
    // Opens what hides the carets (on purpose: find, go to line, the outline).
    void revealCaret() override;
    // The text was replaced wholesale (a file opened or read again): nothing
    // is collapsed but what the preference says.
    void documentReset();
    // For tests: the hint after the folded heading that starts on `line`
    // ("· 3 paragraphs hidden"), the label and detail of the chip of a
    // collapsed block (null for a row that is not a chip).
    QString foldHintAt(int line);
    // For tests: the room reserved over the block starting on `line` for its
    // strip (0 if it has none).
    qreal stripHeightAt(int line);
    // For tests: whether a click at this viewport point folds or opens something.
    bool isFoldSpot(const QPoint &point) { return foldSpotAt(point).where != FoldSpot::None; }
    QString chipTextAt(int line);
    // For tests: the pointer is over the row showing `line` (what the strip
    // and the heading's chevron wait for); -1: nowhere.
    void setHoverLine(int line);
    // For tests: where a click collapses (open) or opens (collapsed) the
    // block, or folds a section, that starts on `line`, in viewport coordinates.
    QRect foldSpotRect(int line);
    // For tests: where a cell of the rendered table starting at `line` is, in
    // viewport coordinates; null if it is not shown as a table.
    QRect tableCellViewRect(int line, int row, int col);

    // Read mode: the document in columns (DocumentTab turns it on), to read
    // when the view is locked and to edit when it is not. It flows through
    // columns of body text (at the font and zoom of the moment). They narrow
    // to fit the count, and fewer show if they still cannot fit. Centred, a
    // screen at a time (md::ReadFlow): page turns, nudges of a line, no
    // scroll bar. Where the view is, is a source line, which every change of
    // layout keeps, and so does leaving read mode. Before a large document's
    // first parse (its source shows line by line) the view scrolls as usual
    // until the parse arrives. Turned on, the first screen starts at
    // startLine (-1: where the view is scrolled to).
    void setReadMode(bool on, int startLine = -1);
    bool isReadMode() const { return m_readMode; }
    // The source line the screen starts on in read mode (where leaving it
    // scrolls to).
    bool showsTextEnd() override;
    // The file is about to go on at its end (a reload): see liveLines().
    void reloadAppends();
    int readTopLine() const { return int(m_readLinePosition); }
    // 0: as many columns as fit at the requested width.
    void setReadColumns(int columns);
    int readColumns() const { return m_readColumns; }
    void setReadChars(int chars);
    int readChars() const { return m_readChars; }
    // Scroll (not read mode): the text column at most this many characters of
    // body text wide, centred in the view, like a web article. 0: the whole
    // width, as ever. The tab sets it for View Only only.
    void setScrollChars(int chars);
    int scrollChars() const { return m_scrollChars; }
    // How many columns fit at the minimum width, and how many show; 1 out of
    // read mode.
    int readMaxColumns();
    int readColumnCount();
    // Shown and maximum characters per column at the shown count.
    std::pair<int, int> readColumnChars();
    // The moves. Out of read mode they do nothing.
    void readPageForward();
    void readPageBack();
    void readNudge(int lines); // Negative: up.
    void readToStart();
    void readToEnd();
    // The source lines on screen (0-based, both included); (-1, -1) out of
    // read mode or before the first parse.
    std::pair<int, int> readLineRange();
    // Read mode shows columns (not the source standing in for a parse).
    bool showsReadColumns() const { return readActive(); }
    // For tests: the screen shown, where a column is, and where a segment's
    // part of its row is (without a repeated header), in the viewport.
    const md::Screen &readScreen();
    QRect readColumnRect(int column);
    QRect readSegmentRect(int column, int index);
    // For tests: how far the table or equation that starts on `line` is
    // scrolled sideways (0 if it is not wider than its column), the
    // scrollbar under a segment's part of one, and its Open button.
    qreal readOffsetOfLine(int line);
    QRect readBarRect(int column, int index);
    QRect readOpenRect(int line);
    // For tests: whether the render context asks for blocks that overflow.
    bool rendersOverflow() { return renderContext().overflow; }
    // For tests: the least size of a diagram's text (RenderContext::diagramTextFloor).
    qreal rendersDiagramTextFloor() { return renderContext().diagramTextFloor; }
    // For tests: the rendered block of the row holding `line`, or null.
    const RenderedBlock *renderedBlockOfLine(int line);
    // Locked, the screen moves only to a caret put elsewhere on purpose; a
    // view that is edited follows its caret (setCaretMove).
    void ensureCursorVisible() override;
    int lastTextRow() override;
    void showTextEnd() override;
    bool canFollow() const override;
    void centerCursor() override;
    void scrollPage(bool forward) override;
    void setReadOnly(bool on) override;
    // For tests: where the caret at a document position is drawn, in the
    // viewport (null: not on the screen), and where the shade over the
    // selected cells, rows or columns is (a rectangle a part of the table).
    QRectF caretViewRect(int position) { return caretRect(position); }
    QList<QRectF> tableSelectionRects() { return selectionViewRects(); }

Q_SIGNALS:
    // Text was typed in the box over a table's cell. The document has it
    // when the box ends, or with takeCellText().
    void cellTyped();
    // A link was clicked in rendered text (not a task checkbox).
    void linkActivated(const QString &url);
    // Something to say in the status bar for a moment.
    void notice(const QString &text);
    // Read mode: the screen, or the number of columns that fit, changed.
    void readChanged();

protected:
    int rowCount() const override;
    Row row(int index) const override;
    int rowOfLine(int line) const override;
    int nextRowWithHeight(int index) override;
    int previousRowWithHeight(int index) override;
    qreal renderedRowHeight(const Row &row, qreal width) override;
    void paintRenderedRow(QPainter &painter, const Row &row, const QRectF &rect) override;
    int hitTestRenderedRow(const Row &row, const QPointF &point) override;
    bool renderedRowPressed(const Row &row, const QPointF &point, QMouseEvent *event) override;
    std::vector<LineAnchor> rowLineAnchors(const Row &row, qreal height) override;
    void paintLineBackground(QPainter &painter, int line, const QRectF &rect) override;
    void rowsMayHaveChanged() override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    bool event(QEvent *event) override;
    void editStarting() override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void addToContextMenu(QMenu *menu, const QContextMenuEvent *event) override;
    bool viewportEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    // The commands on the selected cells, rows or columns (the context menu
    // of a selection); the labels count what is selected.
    void populateSelectionMenu(QMenu *menu);
    bool hasTableSelection() const { return m_tableSel.active; }
    QTextCursor lineUnitAt(int position) const override;
    void changeEvent(QEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    qreal touchPageLineHeight() override;
    void touchTurnPage(bool forward) override;
    bool touchNudge(int lines) override;
    bool touchCanNudge(int direction) override;
    bool touchTapActivates(const QPointF &point) override;
    bool touchSlide(const QPointF &point, qreal dx) override;
    qreal textWidth() const override;
    int rowAtPoint(const QPointF &point, QPointF *origin) override;
    int positionAt(const QPointF &point) override;
    bool inColumns() const override { return readActive(); }
    QRectF caretRect(int position) override;
    int dragDirection(const QPointF &point) override;
    void dragTick(const QPointF &point) override;

private:
    struct RowInfo
    {
        Row row;
        int span = -1; // Index into the model's spans, -1 for gaps.
        int item = -1; // Index into m_itemRows: a row of a long list's item.
        bool chip = false;   // A collapsed block: the row shows its chip.
        bool folded = false; // A heading or summary whose section is folded: the row runs on over it.
        bool closed = false; // The summary of a closed section (one all in one block hides no rows).
        QString hint;        // ... "· 3 paragraphs hidden", shown after the heading.
        // Pictures that stand together in paragraphs of their own are one
        // row: the last of its spans (see rebuildRows); -1: just the one.
        int lastSpan = -1;
        bool joined = false; // ... and so are those of lines being edited.
    };
    // Long lists show an item a row (see itemRows): each item renders on its
    // own (RenderedBlock::createItem) and the view draws its marker, so that
    // typing in an item, or adding one, renders that item alone, however
    // long the list.
    struct ListItems; // The items of a list's HTML (VisualView.cpp).
    struct ItemList
    {
        bool ordered = false;
        bool markers = true; // Not a list of tasks only.
        int start = 1;
        int block = -1;      // The parsed list; its HTML holds the items not edited since.
        // Runs of items edited since the parse, each parsed again on its own.
        struct Live
        {
            QByteArray html;
            std::vector<QString> math;
        };
        std::vector<Live> live;
    };
    struct ItemRow
    {
        int list = -1;  // In m_itemLists.
        int index = 0;  // In the list.
        int from = 0;   // The item's <li>...</li> in its HTML.
        int to = 0;
        int line = 0;   // Its first line, from the first line of its HTML.
        int taskBase = 0; // The line its HTML's task boxes count from.
        int live = -1;  // In ItemList::live, or -1: in the parsed list.
        int parsed = -1; // Its index in the parsed list, if it is from it.
    };
    // A render and the source it was made from.
    struct Render
    {
        QString source;
        QString key;
        std::shared_ptr<RenderedBlock> block;
        core::BlockKind kind = core::BlockKind::Html;
        int cost = 0;     // KiB, of the block.
        // Markdown text (paragraphs, headings, lists, quotes) rather than
        // raw HTML, code or pictures: typing can go into its rendering.
        bool textual = false;
        quint64 used = 0; // The last frame (see m_frame) that asked for it.
        QString html; // A list item's (RenderedBlock::createItem): what it was made from.
        // What a table, figure, equation or code block says of itself (see
        // folding::chipText), for its strip and chip.
        QString chipLabel;
        QString chipDetail;
        int joinedLines = 0; // In m_renders, of a joined row (RowInfo::joined): its lines.
        // Width and fonts this block's layout was made for (for lazy reflow on resize/zoom).
        qreal laidWidth = -1;
        QFont laidFont;
        QFont laidCodeFont;
    };
    // What the view knows of a block it may show in parts (see
    // RenderedBlock::createPart), for one parse.
    struct LongBox
    {
        int parts = -1; // RenderedBlock::isLongCodeBox, -1 until asked.
        int wrap = -1;  // RenderedBlock::wrapsAnywhere, -1 until asked.
    };

    // Where the view is in the source: the line position at the top, and
    // whether the caret shows.
    struct Place
    {
        qreal top = 0;
        bool caretShown = false;
    };
    Place place();
    void restorePlace(const Place &place);
    void rebuildRows();
    // The rows of the one span an edit made, and the gaps around it, built
    // again in place of those they replace; the rows after move by the
    // lines and spans the edit added. False (nothing changed) when what the
    // rows are made from is not all at hand (see rebuildRows).
    bool patchRows(const std::vector<std::pair<int, int>> &expanded, const std::vector<int> &caretGaps,
                   const std::vector<int> &foldCarets, bool revealing, std::unordered_map<int, size_t> &foldAt,
                   std::vector<bool> &keepFold, const std::function<bool(int, int, size_t)> &build);
    // The kind of a block of the last parse, and the section a heading of it
    // heads: up to (not including) the block `end`, and what it holds as the
    // hint after the heading. Kept for one parse.
    folding::Fold blockClass(int blockIndex);
    struct Section
    {
        int end = 0;
        QString hint;
    };
    const Section &sectionOf(int blockIndex);
    // The foldable sections written in the document (<details>), of the last
    // parse: by their first block, and the blocks that end one.
    struct Sections
    {
        std::vector<folding::DetailsSection> list;
        std::unordered_map<int, int> byFirst;
        QSet<int> ends;
        // How many sections are open after each block (none: no sections).
        std::vector<int> around;
    };
    const Sections &sections() const;
    const folding::DetailsSection *sectionAt(int blockIndex) const;
    // Rows by what they show of one: its summary, or nothing (its end tag).
    bool isSummaryRow(int index) const;
    bool isSectionEnd(int index) const;
    // How far a row's block is moved in: a step for each section it is in
    // (RenderedBlock::sectionIndent). Lines of source are not.
    qreal sectionIndent(int index) const;
    int summaryEnd(int line, int last) const;
    // Whether a caret is after the summary in the block that has it.
    bool caretInSectionStart(int line, int last, const std::vector<int> &carets) const;
    // Closes the sections new in this parse that the source has closed.
    void syncSections();
    void toggleSection(int index);
    bool toggleSectionAtCaret();
    void collapseBlocks(bool sections);
    // The fold on a line, or -1.
    int foldIndexAt(int line) const;
    void addFold(int line, FoldKind kind);
    void removeFold(int line);
    // Folds what starts on `line`, or opens it: all the blocks of its row,
    // of pictures that stand together.
    void foldRow(int line, FoldKind kind, bool folded);
    // The rows were laid out with other folds: forget what they showed.
    void foldsChanged();
    // The fold at `line` was clicked (the chevron, the chip, the strip).
    void toggleFoldAt(int line, FoldKind kind);
    struct FoldSpot
    {
        enum Where { None, Chevron, Chip, Strip, Open, Summary } where = None;
        int line = -1;
        qreal top = 0; // Of the row, in the viewport.
    };
    FoldSpot foldSpotAt(const QPointF &point);
    bool foldPressed(QMouseEvent *event);
    // The Open button at the right end of the strip `rect` of a block wider
    // than its column (read mode).
    QRectF openRect(const RenderedBlock *block, const QRectF &rect);
    // Shows the whole of a wide block in the picture viewer.
    bool openWideBlock(const Row &row);
    // Hands `request` to the item handler, or opens its window.
    void showItem(const ItemRequest &request);
    // ItemRequest::refresh, from the parse (not the rows, which may not be
    // rendered): `viewer` shows the item of `kind` at `first` to `last` again.
    ItemRefresh refreshItem(QDialog *viewer, ItemRequest::Kind kind, const QString &picture, bool set, int first,
                            int last);
    // The title of the heading the block that starts on `line` is under.
    QString headingBefore(int line);
    // The strip of a table, figure, equation or code box (shown while the
    // pointer is over the block or the strip): drawn over the space above the
    // block (spacing::betweenBlocks), its bottom on the block's top, so that
    // these blocks are spaced as paragraphs; where that space is lower than
    // the strip, it covers the block's top edge too, never the block above.
    // `rect` is the strip's own (stripRect).
    void paintStrip(QPainter &painter, const RenderedBlock *block, const Render *render, const QRectF &rect);
    // The space above row `index` down to the nearest row showing something.
    qreal roomAbove(int index);
    // The strip of row `index`, whose top-left (not slid) is `rowTopLeft`.
    QRectF stripRect(int index, const QPointF &rowTopLeft, const RenderedBlock *block);
    // Its chevron and label (a click there collapses the block).
    QRectF stripLabelRect(const QRectF &strip, const Render *render);
    // The strip under a point (shown or not), with its row.
    struct StripHit
    {
        int index = -1;
        QRectF rect;
        qreal rowTop = 0;
    };
    std::optional<StripHit> stripAt(const QPointF &point);
    void paintHeadingMarks(QPainter &painter, const RowInfo &info, const RenderedBlock *block, const QRectF &rect);
    RenderContext context() const;
    QFont bodyFont() const;
    // One line of rendered body text (blank-line gaps and rows not rendered yet are sized from it).
    qreal bodyLineHeight() const;
    qreal bodyLineHeightRatio(const QFont &font) const;
    // context(), made once for a frame (it reads fonts and settings).
    const RenderContext &renderContext();
    // Where a caret `offset` characters into a row's source is drawn, from
    // the row's top-left.
    QRectF renderedCaretRect(const Render &render, int offset) const;
    // The render of a rendered row (a block, or a part of one), or null.
    const Render *rendered(const Row &row);
    const RenderedBlock *renderedForRow(const Row &row);
    // The render kept for a row at the current width, or null; makes none.
    const Render *memoized(const Row &row) const;
    int spanForRow(const Row &row) const;
    // The height of a rendered row's own content (a gap row: none).
    qreal ownRowHeight(const Row &row, int index);
    // The space between blocks a rendered row carries under its content
    // (see spaceUnderRow in VisualView.cpp).
    qreal spaceUnderRow(int index);
    // A row that shows nothing of its own: a blank line not open for
    // editing, or a block that renders as nothing (link definitions).
    bool isSpacerRow(int index) const;
    // A blank line not open for editing right after another: it takes no
    // room at all (see spaceUnderRow).
    bool isFlatRow(int index) const;
    // The run of flat rows `index` is in, as [first, end), found once for
    // each version of the rows (see nextRowWithHeight).
    std::pair<int, int> flatRun(int index);
    // Rows of one block (its parts, the items of a long list).
    bool sameBlock(int a, int b) const;
    // Whether the rows were made from the model as it is now. A hidden
    // view's rows wait for it to be shown (rowsMayHaveChanged) while the
    // model's spans change with every edit: theirs are of an older parse.
    bool rowsMatchModel() const;
    LongBox &longBox(int blockIndex);
    bool mayBeLongList(int blockIndex);
    // Whether a span shows as a code box in parts.
    bool madeInParts(int span);
    // Adds rows for the items of the span (lines line..last) if it is a long
    // list that can be shown so; false (and nothing added) otherwise.
    bool itemRows(int span, int line, int last);
    // The items of a list of the last parse (blocks of either size), once a parse.
    const ListItems &parsedItems(int blockIndex);
    // The render of an item row (see ItemRow), made once per source and HTML.
    Render itemRender(const ItemRow &item, const QString &source, const RenderContext &ctx, FigureIndex::Place place);
    Render itemRender(const QString &html, const QStringList &math, const QString &source, const RenderContext &ctx);
    // Renders the items of a list block of a parse made apart (see rendersAs)
    // as rows would: the block's text, or null if it is not a list shown so.
    QString itemsText(const core::Block &block, const QString &source, const RenderContext &ctx);
    const ItemRow *itemOfRow(int index) const;
    // The row index of an item next to the one in row `index` (direction -1
    // or 1), or -1 if there is none in its list.
    int neighbourItem(int index, int direction) const;
    // An item of the parsed list `blockIndex` renders irregularly
    // (RenderedBlock::isRegularItem): the list shows whole, this parse.
    void irregularItem(int blockIndex);
    // Notes an edit's lines (see m_editRanges).
    void noteEdit(int from, int removed, int added);
    void toggleTask(int line);
    bool zoomClick(const QMouseEvent *event) const;
    bool openPicture(const Row &row, const RenderedBlock *block, const QPointF &point, const QMouseEvent *event);
    RenderedSelection selectionForRow(const Row &row, const RenderedBlock *block, const QString &source) const;
    void clearRenderCache();
    // Diagrams or downloads finished: blocks that waited for them render again.
    void asyncRenderReady();
    // Formulas finished: only the blocks waiting on those formulas render again.
    void asyncMathReady(const QStringList &mathKeys);
    void trackPending(const QString &key, const std::shared_ptr<RenderedBlock> &block);
    void dropPendingMathRenders();
    bool remoteImagesAllowed() const;
    // Shows the bar asking whether to load the document's remote pictures
    // while that is undecided and the document has any.
    void updateRemoteBanner();
    void showRareBanner();
    void resetRareBanner();
    QHBoxLayout *makeBanner(QFrame *&banner, QLabel *&label, const QString &name);
    void layoutBanner();
    void resetRenders();
    // Forgets the stand-ins of blocks still being drawn (diagrams, remote
    // pictures), which then render again when asked for.
    void dropPendingRenders();
    void reflowRenders();
    // The toolbar over the table being edited: shown while the caret is in a
    // table of an editable view with the focus; the update is made once the
    // event being handled is done.
    void scheduleToolbarUpdate();
    void updateTableToolbar();
    void toolbarOperation(md::TableOp op);
    // In columns: what the column in use shows of a table; null if nothing.
    QRectF tableAreaInColumn(int firstLine, int lastLine);

    // Pictures and diagrams fit a box (RenderContext::figureWidth and
    // figureHeight); pointing at one shows a bar to make it smaller or
    // larger, kept in the reading layout in use (m_layouts).
    //
    // The most a picture's height may be: three quarters of what the view
    // shows, in steps, so that a window being resized does not render the
    // blocks with figures at every pixel.
    qreal figureBoxHeight() const;
    // Forgets the renders of blocks that may have figures; false if none was kept.
    bool dropFigureRenders();
    // Shows the bar over the figure under the point (viewport coordinates), or hides it.
    void updateFigureBar(const QPoint &point);
    void placeFigureBar(int line, const RenderedBlock::Figure &figure, const QPointF &rowOrigin);
    void hideFigureBar();
    void figureAction(int action); // A FigureBar::Action.
    // Takes the sizes of the layout in use, if they or it changed: true if
    // figures have other sizes now (the caller lays out again).
    bool takeFigureScales();
    void figureScalesChanged(); // The layouts say they changed.
    // Where the figures of the last parse are, made when it is needed.
    const FigureIndex &figureIndex();
    // The place of a row's figures among the document's (a block edited since
    // the last parse: where it was).
    FigureIndex::Place figurePlace(const Row &row);
    // renderContext() with the sizes of a block's (an item's) figures.
    const RenderContext &contextWith(const RenderContext &ctx, const QList<figures::Found> &found,
                                     FigureIndex::Place place);
    FigureIndex::Place placeOfSpan(int span) const;

    // Pictures that stand together (VisualViewPictures.cpp). Which they are,
    // figures::pictureGroups() says; how they are shown, key::picturesTogether
    // and what the user chose for the group (m_groupChoices).
    //
    // The group a block of the last parse is in, or null.
    const figures::PictureGroup *groupOfBlock(int block);
    // How the document knows the pictures of a group: their ids, and which of
    // that id each is. Of blocks parsed on their own (edited lines), from
    // `edited` on.
    using PictureKeys = QList<std::pair<QString, int>>;
    PictureKeys pictureKeys(const QList<figures::GroupPicture> &pictures,
                            std::optional<FigureIndex::Place> edited = std::nullopt);
    // What the user chose for a group (nothing: the default), and how it is shown.
    GroupChoice groupChoice(const QList<figures::GroupPicture> &pictures,
                            std::optional<FigureIndex::Place> edited = std::nullopt);
    PicturesTogether howShown(const GroupChoice &choice) const { return choice.together.value_or(m_together); }
    // The pictures a row shows, of the group they are in.
    struct PictureRun
    {
        QList<figures::GroupPicture> pictures; // All of the group.
        std::optional<FigureIndex::Place> edited; // See pictureKeys().
        int first = 0; // Those of the row...
        int count = 0;
        std::vector<int> lines; // ... with the line of each in the row.
        GroupChoice choice;
    };
    std::optional<PictureRun> pictureRun(const Row &r);
    // Blocks one after the other as one, with the HTML of all.
    static core::Block joinedBlock(std::span<const core::Block> blocks);
    // renderContext() with what the user made of a row's figures.
    const RenderContext &blockContext(const RenderContext &ctx, const core::Block &block, const Row &r);
    void setGroupChoice(const PictureRun &run, const GroupChoice &choice);
    // The layout in use, and the setting, show some group in another way
    // than the rows have it.
    bool groupsRegroup() const;
    void togetherChanged(); // key::picturesTogether
    // A click on a small picture of "One Large": it is shown large.
    bool smallPicturePressed(const Row &r, const RenderedBlock *block, const QPointF &point, const QMouseEvent *event);
    // The viewer with the pictures of a group, at picture `index` of it.
    bool openGroup(const Row &r, int index);
    // A picture in the viewer; `later`: read when it is shown.
    static ImageViewer::Entry pictureEntry(const std::shared_ptr<const RenderedBlock> &block,
                                           const RenderedBlock::Picture &picture, bool later);
    // "Pictures Together", for the group of row `index` at `point` (as addCopyMenu).
    void addPicturesMenu(QMenu *menu, int index, const QPointF &point, bool atCaret);
    // A picture shown smaller than it is, shown large while the pointer
    // rests on it (key::enlargePictures).
    void updatePeek(const QMouseEvent *event);
    void showPeek();
    void hidePeek();
    void pictureReady(); // Some picture was read or came: the one waited for?
    void paintPeekMark(); // The outline of the picture shown large.
    QRectF m_paintedStrip; // The label over a block's top, as painted last.

    // Copying (VisualViewCopy.cpp): the menu's entries for the table,
    // formula or code of row `index` at `point`, relative to the row's
    // top-left; `atCaret`: the caret's place, for the menu's key.
    void addCopyMenu(QMenu *menu, int index, const QPointF &point, bool atCaret);
    // The part `rect` of the block (a table) as a picture.
    void copyPicture(const RenderedBlock &block, const QRectF &rect);
    // Shows a formula of the row on `line` in the picture viewer.
    void openFormula(int line, const RenderedBlock::Formula &formula);
    static ImageViewer::Entry formulaEntry(const RenderedBlock::Formula &formula);
    // How ItemRequest::picture names a formula in text (one that is a block
    // of its own: empty), and that formula in a block made again.
    static QString formulaKey(const RenderedBlock::Formula &formula);
    static std::optional<RenderedBlock::Formula> formulaOfKey(const RenderedBlock &block, const QString &key);
    // Code shown as code; its text without the fences.
    bool isCodeRow(int index);
    QString codeOfSpan(int span);
    // Shows the Copy button on the code under the point (viewport
    // coordinates), in the corner that is on screen, or hides it.
    void updateCodeBar(const QPoint &point);
    void placeCodeBar(int index, const QPoint &point);
    void hideCodeBar();

    // Cell editing in rendered tables: a click on a cell of a rendered
    // table (editable view) opens a text box over it instead of the table's
    // source; see TableCellEditor. The table commands act on that cell then.
    bool tableCellPressed(const Row &row, const QPointF &point, QMouseEvent *event);
    // `line` is the table's first line.
    bool openCellEditor(int line, int row, int col);
    void closeCellEditor(TableCellEditor::Exit how);
    // Puts the box over its cell; false if the cell is gone or has changed.
    bool placeCellEditor();
    struct CellTarget;
    // Writes `text`, of the box, into the cell; false if nothing changed.
    bool setCellText(const CellTarget &cell, const QString &text);
    void tableTargetEditing() override;

    // Editing in rendered text (VisualView.cpp, "Rendered editing").
    // Blocks edited in rendered text render from a parse of their own source
    // at once (a "live" render), not from the last parse of the document.
    // The live lines are those of the last edit made through this view.
    bool liveLines(int *first, int *last) const;
    // The blocks of a source parsed alone; the last few are kept.
    const rust::Vec<core::Block> &liveBlocks(const QString &source);
    // The render of a block of a live parse (lines firstLine.. of the
    // document); made once per source, kept in m_cache.
    bool mayHaveFigure(const QString &source) const;
    Render liveRender(const core::Block &block, const QString &source, int firstLine, const RenderContext &ctx);
    QString renderKey(const RenderContext &ctx, core::BlockKind kind, const QString &source) const;
    // The rendered row holding a document position, with its render.
    struct Spot
    {
        int index = -1; // Row.
        int lastIndex = -1; // Several rows: the items of a long list.
        Row row;        // Of several rows: from the first's first line to the last's last.
        bool items = false; // Rows of a long list's items: parses of it render so (see rendersAs).
        int start = 0;  // Document position of the row.
        QString source;
        QString text;   // Rendered.
        std::shared_ptr<RenderedBlock> block;
        // Markdown text: not a table, raw HTML, a picture.
        bool textual = false;
        // Text that typing goes into (not too long to render per keystroke).
        bool editable = false;
        int offsetOf(int position) const; // Rendered offset of a document position.
        int positionOf(int k) const { return start + caretSourceOffset(text, source, k); }
    };
    std::optional<Spot> spotAt(int position);
    // The items in rows [first, last] of a long list as one spot (their
    // texts with a line break between them, as the whole list's).
    std::optional<Spot> spotOverItems(int first, int last);
    // The spot of a caret: its row, or the items its selection covers.
    std::optional<Spot> spotFor(const QTextCursor &cursor);
    // Whether `source` (lines from firstLine on) renders as `expected`
    // (whitespace aside); its renders are kept for the paint. `items`: a
    // long list renders an item at a time, as its rows will.
    bool rendersAs(const QString &source, int firstLine, const QString &expected, bool items = false);
    // Backspace (or Delete) over the line break in rendered character
    // `breakAt` of the spot's text: joins a list item with the one before
    // (after). False if it is not between two list items.
    bool joinItems(const Spot &spot, int breakAt);
    // Replaces [from, to) of the row's source (Spot::start on) as one edit
    // made by typing, and puts the caret at `caret` (a document position).
    void applyEdit(int from, int to, const QString &text, int caret);
    // Key handlers for a caret in rendered text; false: not handled.
    bool renderedKey(QKeyEvent *event);
    bool typeRendered(const QString &text);
    bool typeOnBlankLine(const QString &text);
    bool deleteRendered(bool forward);
    bool enterRendered();
    void moveRendered(int key, bool select);
    // An edit rendered text cannot take: open the caret's block as source
    // (at `caret` if not -1) and let the source editor make it.
    void openAndForward(QKeyEvent *event, int caret = -1);
    // Whether a viewport point is off the text: the side margins, a blank
    // line between blocks, below the end.
    bool blankAt(const QPointF &point);
    // The handlers for rendered text, after the table's (selection, edges).
    void typingKeyPress(QKeyEvent *event);
    void typingMousePress(QMouseEvent *event);
    void typingMouseDoubleClick(QMouseEvent *event);

    struct CellTarget
    {
        int line = -1; // First line of the table's block.
        int at = 0;    // The table's first line, in the block (an HTML
                       // table can be inside a <div>).
        int row = 0;
        int col = 0;
        QString original; // The cell's source in the document now.
        QString opened;   // The same when the box opened: what Esc goes back to.
        QString taken;    // The box's text the document has already.
    };
    TableCellEditor *m_cellEditor = nullptr;
    CellTarget m_cell;
    bool m_takingCell = false; // In takeCellText().
    // A press on a cell: a click (no drag) opens the box when the button
    // comes up; a drag selects text as anywhere. The caret is where it was
    // before the press moved it.
    struct PendingCell
    {
        bool active = false;
        int line = 0;
        int row = 0;
        int col = 0;
        QPoint pos;
        QPointF point; // In the block.
    } m_pendingCell;

    // Cells, rows and columns selected in a rendered table (editable view):
    // by dragging from one cell to another, or along the band just above the
    // table (columns) or left of it (rows). The selection is painted over the
    // rendered table and goes with the first edit of the document.
    enum class SelectionMode { Cells, Columns, Rows };
    struct TableSelection
    {
        bool active = false;
        SelectionMode mode = SelectionMode::Cells;
        int line = -1; // First line of the table's block.
        int at = 0;    // The table's first line, in the block.
        int rows = 0;  // Size of the table.
        int cols = 0;
        int anchorRow = 0;
        int anchorCol = 0;
        int row = 0; // The far corner.
        int col = 0;
        int revision = -1; // Of the document.
        int top() const { return mode == SelectionMode::Columns ? 0 : qMin(anchorRow, row); }
        int bottom() const { return mode == SelectionMode::Columns ? rows - 1 : qMax(anchorRow, row); }
        int left() const { return mode == SelectionMode::Rows ? 0 : qMin(anchorCol, col); }
        int right() const { return mode == SelectionMode::Rows ? cols - 1 : qMax(anchorCol, col); }
        bool operator==(const TableSelection &other) const
        {
            return active == other.active && mode == other.mode && line == other.line && anchorRow == other.anchorRow
                   && anchorCol == other.anchorCol && row == other.row && col == other.col;
        }
    };
    // What a rendered table is, as far as the source says (see checkTable).
    struct TableCheck
    {
        int line = -1;
        int revision = -1;
        const RenderedBlock *block = nullptr;
        bool ok = false; // One table, with the cells the source has.
        bool canInsert = false;
        int at = 0;
        md::TableInfo info;
    };
    // Where the pointer is on a table: on a cell, on the band above a column
    // or left of a row, or at a border between two columns or rows.
    enum class TableZone { None, Cell, Column, Row, InsertColumn, InsertRow };
    struct TableSpot
    {
        TableZone zone = TableZone::None;
        int line = -1;
        int at = 0;
        int rows = 0;
        int cols = 0;
        int index = -1; // The column or row, or the border (0 is before the first).
        int row = -1;   // For a cell.
        int col = -1;
        QPointF origin; // Of the table's block, in the viewport.
        // The part of the table on screen there (in columns; else all of it).
        qreal left = 0;
        qreal right = 0;
        qreal bottom = 0;
        const RenderedBlock::TableGrid *grid = nullptr;
    };
    // The quick-insert mark shown: a line along a border and a plus on it.
    struct TableHover
    {
        TableZone zone = TableZone::None;
        int line = -1;
        int index = -1;
        QPointF origin;   // Of the table's block.
        QPointF center;   // Of the plus, in the viewport.
        QPointF from;     // The ends of the line.
        QPointF to;
        QRect area;       // To repaint.
    };
    struct TableDrag
    {
        bool active = false;
    };
    const TableCheck &checkTable(const Row &row, const Render *render);
    TableSpot tableSpotAt(const QPointF &point);
    void setTableHover(const TableSpot &spot);
    void clearTableHover();
    void tablePressed(const TableSpot &spot, QMouseEvent *event);
    void insertAtBorder(const TableSpot &spot);
    // Starts (or with `extend`, grows) a selection on the table of `spot`.
    void selectTableCells(SelectionMode mode, const TableSpot &spot, int row, int col, bool extend);
    void updateTableDrag(const QPointF &point);
    void setTableSelection(const TableSelection &selection);
    void clearTableSelection();
    // False (and forgets the selection) if the document changed since.
    bool tableSelectionValid();
    // Where the selection is, in the viewport (in columns a table may show in
    // several parts); empty if not in view.
    QList<QRectF> selectionViewRects();
    void paintTableOverlay(QPaintEvent *event);
    // Runs a table command on the selected rows, columns or cells.
    bool selectionOperation(md::TableOp op);
    // The table info of the selection's first cell, with what each command
    // does on the selection (not on the cell alone) in `available`.
    md::TableInfo selectionInfo();
    bool dragStartedOnCell(QMouseEvent *event);
    TableSelection m_tableSel;
    TableHover m_tableHover;
    TableDrag m_tableDrag;
    TableCheck m_tableCheck;
    QHash<int, QCursor> m_edgeCursors; // The arrows at a table's edges, by pixel ratio.

    TableToolbar *m_tableToolbar = nullptr;
    FigureBar *m_figureBar = nullptr;
    CodeBar *m_codeBar = nullptr;
    int m_codeBarLine = -1; // The first line of the code it is on.
    // The figure the bar is over: the first line of its block's row, and its
    // number in the block.
    struct FigureHover
    {
        int line = -1;
        int index = -1;
        QRectF rect; // In the viewport.
    } m_figureHover;
    // The choices for groups of pictures, of the layout shown.
    GroupChoices m_groupChoices;
    PicturesTogether m_together = PicturesTogether::SideBySide; // key::picturesTogether
    QList<figures::PictureGroup> m_pictureGroups; // Of the last parse...
    std::vector<int> m_groupOfBlock;              // ... by block, -1: in none; empty: no groups.
    int m_pictureGroupsGeneration = -1;
    bool m_awaitsPictures = false; // Some picture of a group drawn is still read from its file.
    class PicturePeek;
    QPointer<QWidget> m_peek; // A PicturePeek, of the window.
    // How large the user made figures, in the document (takeFigureScales).
    QPointer<ReadingLayouts> m_layouts;
    QString m_layoutName;
    FigureScales m_figureScales;
    LayoutView m_figureScalesOf;
    int m_figureScalesSerial = -1;
    bool m_sizingFigure = false; // In figureAction().
    int m_figureRevision = 0; // Bumped when m_figureScales changes.
    FigureIndex m_figureIndex;
    int m_figureIndexGeneration = -1;
    RenderContext m_contextWithFigures; // See contextWith().
    bool m_figuresRendered = false; // A block that may have figures was rendered.
    bool m_showsPictures = false;   // Counted in picturedViews (see the destructor).
    bool m_toolbarUpdatePending = false;
    bool m_hasFocus = false; // Not counting the toolbar's menu taking it.

    MarkdownModel *m_model;
    std::function<bool(const ItemRequest &)> m_itemHandler;
    QString m_baseDirectory;
    bool m_highlightActiveBlock = true;
    std::vector<RowInfo> m_rows;
    std::vector<int> m_lineToRow;
    QSet<int> m_expandedBlocks; // Span indices.
    struct Fold
    {
        QTextCursor anchor; // At the first line of the block, or the heading.
        FoldKind kind = FoldKind::Other;
    };
    std::vector<Fold> m_folds;
    // The document was just opened: its blocks start as the preference says,
    // once its first parse is shown.
    bool m_startFoldsDue = true;
    bool m_revealPending = false; // revealCaret() waits for the rows.
    std::vector<int> m_rowsFoldCarets; // What the rows' folds were opened for.
    int m_hoverLine = -1; // First line of the row the pointer is over.
    bool m_hoverFold = false; // ... and it is on something that folds.
    void updateHover(const QPoint &point);
    // The sections met so far, to tell new ones: whether the source had them
    // open. Closed ones are in m_folds.
    struct KnownSection
    {
        QTextCursor anchor;
        bool open = false;
    };
    std::vector<KnownSection> m_knownSections;
    int m_sectionsGeneration = -1; // The parse they are of.
    bool m_sectionsGiven = false;  // setFoldState() said which are closed.
    mutable Sections m_foldable;
    mutable int m_foldableGeneration = -1;
    std::unordered_map<int, folding::Fold> m_classes;
    std::unordered_map<int, Section> m_sections;
    int m_classesGeneration = -1;
    // Blocks holding the carets show as source (while focused): set by a
    // double click or a fallback edit, cleared by Esc, a click on blank space
    // or the caret moving out of them (see rebuildRows).
    bool m_sourceOpen = false;
    std::vector<std::pair<int, int>> m_openLines; // The open blocks' lines, last built.
    // The lines of the last edit made through this view (see liveLines).
    QTextCursor m_liveStart;
    QTextCursor m_liveEnd;
    struct LiveParse
    {
        QString source;
        rust::Vec<core::Block> blocks;
    };
    std::deque<LiveParse> m_liveParses;
    // The lines edited since the last parse (see noteEdit): lines
    // [first, last] of the parse are now `lines` lines; the others moved by
    // the lines added or taken before them. Sorted, apart. Unknown: edits
    // the view did not see (it was made after them), or too many ranges.
    struct EditRange
    {
        int first = 0;
        int last = 0;
        int lines = 0;
        int delta() const { return lines - (last - first + 1); }
    };
    std::vector<EditRange> m_editRanges;
    bool m_editsKnown = false;
    int m_editLines = 0; // The document's lines after the last edit noted.
    int m_editsGeneration = -1; // The parse the edits are counted from.
    // Rows of long lists' items (see itemRows), as the rows were last built.
    std::vector<ItemList> m_itemLists;
    std::vector<ItemRow> m_itemRows;
    QSet<int> m_itemSpans; // Spans shown an item a row.
    // The items of parsed lists (by block index), for m_listItemsGeneration's parse.
    std::unordered_map<int, std::shared_ptr<const ListItems>> m_listItems;
    int m_listItemsGeneration = -1;
    QSet<int> m_irregularLists; // Parsed blocks shown whole (see irregularItem), this parse.
    // The renders of items of parsed lists not edited since (by block index
    // and item), which edits elsewhere leave as they are; for the render
    // context of m_itemMemoKey.
    std::unordered_map<quint64, Render> m_itemMemo;
    QString m_itemMemoKey;
    // renderContext()'s, for the frame, revision and width it was made at.
    RenderContext m_context;
    quint64 m_contextFrame = 0;
    int m_contextRevision = -1;
    qreal m_contextWidth = -1;
    bool m_contextOverflow = false;
    qreal m_contextFigureHeight = -1;
    int m_contextFigureRevision = -1;
    bool m_contextValid = false;
    QString m_contextKey; // renderKey() of it.
    // Up and Down in rendered text keep the x they started from.
    qreal m_verticalX = -1;
    int m_verticalPosition = -1;
    // Carets of the paint in progress (see paintRenderedRow).
    std::vector<int> m_paintCarets;
    QSet<int> m_partSpans;      // Spans shown in parts (see RenderedBlock::createPart).
    bool m_rowsStale = true;
    // The rows are the source, line by line, while the model parses the
    // document for the first time (see rebuildRows).
    bool m_standIn = false;
    // Rows were built from a parse since the view was last shown.
    bool m_showsParse = false;
    // Not painted since shown; rough heights were handed out meanwhile.
    bool m_unpainted = true;
    bool m_estimated = false;
    // Where the view was when it was hidden, by its real heights (see place()).
    struct HiddenTop
    {
        int line = -1;
        qreal offset = 0;
        qreal position = 0;
    };
    HiddenTop m_hiddenTop;
    // What m_rows were built from, so caret moves that open or close
    // nothing don't rebuild them.
    int m_rowsRevision = -1;
    std::vector<std::pair<int, int>> m_rowsExpanded; // Line ranges shown as source.
    std::vector<int> m_rowsCaretGaps; // Blank lines shown as source for a caret.
    std::vector<int> m_rowsFoldCaretLines; // The lines of m_rowsFoldCarets.
    // Item rows and lists that no row points to since patches (see patchRows).
    int m_itemGarbage = 0;
    bool m_rowsPatched = false;
    bool m_patchRows = true;

    // Renders by size, fonts and source; bounded by cost (KiB).
    QCache<QString, Render> m_cache;
    QSet<QString> m_pendingKeys; // Diagrams and remote/big images still rendering.
    QHash<QString, QSet<QString>> m_pendingMathToRenderKeys; // Math cache key -> render cache keys waiting on it.
    bool m_inPaint = false; // True while paintEvent() runs (prioritizes visible formulas).
    // The render of rendered rows by first line, for the model revision,
    // width and pixel ratio below, so painting doesn't rebuild sources and
    // keys. Only the latest few (see rendered()) are kept: the rest are in
    // m_cache, within its budget, or gone.
    std::unordered_map<int, Render> m_renders;
    std::deque<int> m_renderOrder; // First lines in the order they were set.
    // The cache keys of the blocks rendered since the renders were reset, by
    // first line, with what else made the key (see rendered()).
    struct RenderKey
    {
        QString key;
        int lastLine = -1;
        int blockIndex = -1;
        bool chip = false;
        bool inParts = false;
    };
    std::unordered_map<int, RenderKey> m_renderKeys;
    // Last valid cache key per parsed block index in m_blockKeysGeneration, so
    // an edited block keeps showing its existing render until reparse lands.
    std::unordered_map<int, QString> m_blockRenderKeys;
    int m_blockKeysGeneration = -1;
    qint64 m_renderKiB = 0;
    int m_rendersRevision = -1;
    qreal m_rendersWidth = -1;
    QFont m_rendersFont, m_rendersCodeFont; // What they were made with (see reflowRenders).
    bool m_fontChanged = false;             // A new font: the renders are laid out again for it.
    bool m_rendersOverflow = false;
    justify::Mode m_rendersJustify = justify::Mode::Off;
    qreal m_rendersDpr = -1;
    qreal m_rendersFigureHeight = -1;
    int m_rendersFigureRevision = -1;
    // Bumped by every paint: what a paint shows is kept until the next one.
    quint64 m_frame = 0;
    int m_renderCount = 0;
    int m_reflowCount = 0;
    // Blocks made in parts, by block index of m_longBoxesGeneration's parse.
    std::unordered_map<int, LongBox> m_longBoxes;
    int m_longBoxesGeneration = -1;
    // Whether each block of m_mayBeListsGeneration's parse may show as a long
    // list (see mayBeLongList): -1 until asked.
    std::vector<signed char> m_mayBeLists;
    int m_mayBeListsGeneration = -1;

    // The bar above the text asking about remote pictures (see
    // updateRemoteBanner); the remote addresses are scanned once per parse.
    QFrame *m_rareBanner = nullptr;
    QFrame *m_banner = nullptr;
    QLabel *m_bannerText = nullptr;
    int m_bannerHeight = 0;
    QStringList m_remoteUrls;
    int m_remoteUrlsGeneration = -1;
    QHash<size_t, QStringList> m_remoteScans; // Addresses by hash of a block's HTML.

    // Read mode (VisualViewRead.cpp).
    class ReadRows; // m_rows as md::ReadFlow reads them.
    // Where the columns go, for a viewport size, font and the column settings.
    struct ReadLayout
    {
        QSize viewport;
        qreal fontSize = 0;
        int chars = 0;
        int columns = 0; // Asked for.
        std::pair<int, int> shownChars;
        int serial = -1; // m_readLayoutSerial.
        int count = 1;   // Shown.
        int fit = 1;     // That fit.
        int width = 0;   // Of a column.
        int height = 0;
        int gap = 0;
        int left = 0;    // Of the first column.
        int top = 0;
    };
    bool readActive() const { return m_readMode && !m_standIn; }
    // How paragraphs reach the right edge, by the setting. The whole view the
    // same way: nothing moves when the caret enters or leaves a paragraph.
    justify::Mode justifyMode() const;
    void readJustifySetting();
    enum class Justify { Off, Columns, Everywhere }; // key::justifyText
    Justify m_justify = Justify::Columns;
    // The average width of a character of body text (the text font, zoomed).
    qreal bodyCharWidth() const;
    // Sets the side margins that keep Scroll's column to m_scrollChars.
    void updateScrollMargins();
    const ReadLayout &readLayout() const;
    qreal readLineHeight();
    // The screen as the rows and layout are now (reflowed if they changed).
    const md::Screen &ensureReadScreen();
    // Shows a screen a move made: the place it keeps, the controls, the news.
    void readMoved();
    // The rows a line shown as source wraps to.
    int sourceLineCount(int line);
    // The top of the visual line of a row that has y.
    int lineTopAt(int rowIndex, qreal y);
    // Where a caret is: the row, and the rectangle from the row's top-left.
    struct CaretPlace
    {
        int row = 0;
        QRectF rect;
    };
    std::optional<CaretPlace> caretPlace(int position);
    // The parts of a row on the screen: one, or in columns one in each it
    // goes over, a repeated table header a part of its own.
    struct RowPart
    {
        QPointF origin; // Of the row's top-left (slid), as if it were whole.
        QRectF rect;    // What shows of it.
        int column = 0;
        bool header = false; // A table's header, repeated.
    };
    std::vector<RowPart> rowParts(int index);
    std::optional<RowPart> partOfTableAt(int index, qreal y);
    // The column (the nearest) a caret, or anything else, is in.
    int readColumnOf(const QRectF &rect);
    // Moves the screen (as setCaretMove says) to show a line of a row, and
    // slides a wide block to show a part of it.
    void showReadLine(int rowIndex, qreal y);
    void showReadAcross(int rowIndex, qreal left, qreal right);
    void readPageWithCarets(bool forward, bool select);
    bool readShift(int direction);
    // Around a key press: the note under a column the caret left.
    void readKeyStarting(QKeyEvent *event);
    void readKeyDone();
    void hideReadNote();
    // Where the screen starts, kept through edits so that the text on it
    // stays where it is while the rows around it are made again.
    struct ReadAnchor
    {
        int position = -1; // Of the row's first line; -1: none.
        int line = 0;      // ... its number.
        int y = 0;         // From the row's top.
        bool rendered = false;
        int text = -1;     // The first character shown, if y > 0.
        bool joined = false; // The line was joined to the one before.
        int floatPosition = -1; // Of the pictures the screen starts with.
    };
    void keepReadAnchor();
    void trackReadAnchor(int from, int removed, int added);
    std::optional<md::Position> anchoredStart();
    void noteReadScreen();
    void placeReadControls();
    void updateReadControls();
    void paintRead(QPaintEvent *event);
    // The segment under a viewport point (the nearest column, the nearest
    // segment in it unless `exact`), with its top in the viewport; the
    // repeated header above a part of a table counts as that part's.
    struct ReadHit
    {
        int column = -1;
        int index = -1;  // In the column.
        qreal top = 0;   // Of the segment, its header included.
        bool header = false; // The point is on the repeated header.
    };
    ReadHit readHitAt(const QPointF &point, bool exact);
    // Pictures that moved to the next column: their chip and notes.
    QFont readNoteFont();
    QString readPictureName(int row);
    int readPictureCount(int row); // 0: not a row of pictures.
    QString readPartText(const std::vector<md::Segment> &segments, int index);
    void paintReadPart(QPainter &painter, const std::vector<md::Segment> &segments, int index, int column,
                       const QRectF &rect);
    struct ReadChip
    {
        int row;
        int lastRow;
        int column;
        QRectF box;
    };
    class ReadChipPreview;
    std::unique_ptr<RenderedBlock> makeReadChip(int row, int column, int *lastRow);
    const ReadChip *paintedReadChipAt(const QPointF &point) const;
    std::optional<ReadChip> readChipForPress(const QPointF &point);
    bool readChipPressed(QMouseEvent *event);
    bool readChipHovered(QMouseEvent *event);
    // Whether it showed anything (a glow or a preview).
    bool showReadChipPreview(ReadChip chip, bool touch);
    void clearReadChipPreview();
    void invalidateReadChips();
    void paintReadPictureGlow(QPainter &painter, const QRect &dirty);
    // The row of the chip under a point (-1: none), and the viewer for it.
    int readChipAt(const QPointF &point);
    void openMovedPictures(int row);
    // Where the row's top-left corner is for a hit (rowAtPoint's origin).
    QPointF readOrigin(const ReadHit &hit);
    bool readKey(QKeyEvent *event);
    // A block wider than its column (a table or equation of read mode, a
    // diagram kept from shrinking: RenderContext::diagramTextFloor) slides
    // sideways under its strip, with a scrollbar under it; each keeps its
    // own offset (by its first line) until read mode starts or ends (or its
    // layout changes). The offset of a row, clamped; sliding moves nothing
    // else and lays nothing out again.
    qreal wideOffset(int rowIndex);
    void setWideOffset(int rowIndex, qreal offset);
    // Scrolls the wide block under a viewport point by `dx` pixels; false if
    // there is none.
    bool wideScrollAt(const QPointF &point, qreal dx);
    // The scrollbar of a segment, in the viewport (null if it shows no part
    // of it), and the one at a point (read mode).
    QRectF readBarOf(const ReadHit &hit);
    std::optional<ReadHit> readBarAt(const QPointF &point);
    // Out of read mode: the scrollbar of row `rowIndex` whose top-left (not
    // slid) is at `rowTopLeft`; null if it has none.
    QRectF wideBarOf(int rowIndex, const QPointF &rowTopLeft);
    // Either mode: the row whose scrollbar is at a point, and where the bar
    // of the block that starts on `line` is (null if not on screen).
    std::optional<int> wideBarAt(const QPointF &point);
    QRectF wideBarOfLine(int line);
    bool wideBarPressed(QMouseEvent *event);
    bool wideBarMoved(QMouseEvent *event);
    // The viewport origin of the row showing `line` (its first line), if on screen.
    std::optional<QPointF> rowOrigin(int line);

    // From the last paint of each column, so hovering uses the layout already on screen.
    std::vector<std::vector<ReadChip>> m_readChips;
    ReadChipPreview *m_readChipPreview = nullptr;
    QList<QRectF> m_readPictureGlow;
    int m_readPreviewRow = -1;
    bool m_readPreviewTouch = false;

    bool m_readMode = false;
    int m_readColumns = 0;
    int m_readChars = 75;
    int m_scrollChars = 0;
    qreal m_scrollSide = 26; // The side margin now set (VisualView.cpp's sideMargin until Scroll is limited).
    std::unique_ptr<md::RowSource> m_readRows; // A ReadRows.
    std::unique_ptr<md::ReadFlow> m_readFlow;
    int m_readRevision = 0;     // Of m_rows, for md::Geometry.
    // Runs of flat rows found so far, by their first row, and the version
    // of the rows they were found in (m_readRevision and the count).
    std::map<int, int> m_flatRuns;
    std::pair<int, size_t> m_flatRunsOf{-1, 0};
    bool m_readDirty = true;    // Rows or heights may have changed since the last fill.
    bool m_readNeedsStart = true; // The flow starts at m_readLinePosition.
    qreal m_readLinePosition = 0; // Where the screen starts, as a line position.
    int m_readLayoutSerial = 0; // Bumped when the text font may have changed.
    mutable ReadLayout m_readLayout;
    int m_readWheel = 0;        // Wheel movement not yet worth a line (eighths of a degree or pixels).
    bool m_readWheelPixels = false;
    ReadAnchor m_readAnchor;
    std::weak_ptr<RenderedBlock> m_readAnchorBlock; // What m_readAnchor.text was found in.
    // The part of a row (from and to, from its top) being painted: a caret
    // outside it is drawn in the column that shows it.
    std::pair<int, int> m_paintPart{0, INT_MAX};
    QElapsedTimer m_readDragShift; // When a drag past the last column last moved the view.
    QPointer<columns::CaretNote> m_readNote;
    struct CaretKey
    {
        int column = -1;
        md::Position start;
        bool noted = false; // Once a hold.
    } m_readCaretKey;
    // A mouse event is being handled: the caret it places is on screen.
    bool m_readPointing = false;
    std::unordered_map<int, qreal> m_wideOffsets; // By first line of the block.
    // How far the block being painted is slid (see paintRenderedRow).
    qreal m_wideSlide = 0;
    // A drag of a scrollbar's thumb: the block's row, and where in the thumb it holds.
    struct BarDrag
    {
        bool active = false;
        int line = -1;
        qreal grab = 0;
    } m_wideBarDrag;
    // What readChanged() last told: the screen, the lines and the column sizing.
    struct ReadNews
    {
        md::Position start;
        md::Position end;
        int first = -1;
        int last = -1;
        int fit = 0;
        int count = 0;
        std::pair<int, int> chars;
        bool operator==(const ReadNews &) const = default;
    } m_readNews;
    bool m_readNewsPending = false;
    QAbstractButton *m_readBack = nullptr;
    QAbstractButton *m_readForward = nullptr;
    QAbstractButton *m_readUp = nullptr;
    QAbstractButton *m_readDown = nullptr;
};

} // namespace vn
