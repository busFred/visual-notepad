// Turns one Markdown block into something paintable at a given width:
// rich text, a highlighted code box, a math image or a diagram (Mermaid,
// Graphviz).
#pragma once

#include "vn_core_bridge/lib.h"
#include "FigureIndex.h"
#include "JustifiedText.h"
#include "PicturePolicy.h"
#include "TableText.h"

#include <QByteArray>
#include <QColor>
#include <QFont>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTextDocument>
#include <QUrl>
#include <QVariant>

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

class QPainter;
class QTextList;
class QTextTable;

namespace vn::math {
struct Formula;
}

namespace vn::together {
struct Layout;
}

namespace vn {

class DiagramDrawing;

// The file a picture's address names, from the document's folder. Empty for
// an address that is none on this computer: a web address, another machine's,
// a folder or a device. (A missing file has its path.)
QString localPicturePath(const QUrl &url, const QString &baseDirectory);

// Downloaded pictures as downloaded (their encoded bytes), kept for blocks
// that let their decoded pictures go and read them again later, or are made
// again (printing): such a block reads a picture it was made with from here,
// not from RemoteImages, whose cache may have lost it since (and would not
// download it again: see RemoteImages::maxAttempts). At most `limit` bytes:
// a picture that does not fit is not kept. GUI thread only.
class KeptDownloads
{
public:
    explicit KeptDownloads(qsizetype limit);
    // Keeps the picture at `url` if RemoteImages has it downloaded and it
    // fits; true if it is kept (now or before).
    bool keep(const QUrl &url, const PicturePolicy &policy = {});
    bool contains(const QString &address) const { return m_pictures.contains(address); }
    // The picture at full size, decoded from the kept bytes (as RemoteImages
    // decodes them); and fitted to a column (see cachedRemoteImage). Null if
    // not kept.
    QSize size(const QUrl &url) const;
    QImage fitted(const QUrl &url, qreal width, qreal dpr, const PicturePolicy &policy = {}) const;
    qsizetype bytes() const { return m_bytes; }

private:
    struct Picture
    {
        QByteArray data;
        QSize size;
        bool rare;
    };
    QHash<QString, Picture> m_pictures; // By address
    qsizetype m_limit = 0;
    qsizetype m_bytes = 0;
    int m_id = 0; // For the fitted pictures' cache
};

// Heading sizes, times the body text's, for levels 1, 2, 3 and 4 to 6: the
// style sheet's, which headings are given (over Qt's own larger steps).
inline constexpr qreal headingScale[4] = {1.55, 1.2, 1.07, 1.0};

struct RenderContext
{
    QString baseDirectory; // For relative image paths.
    QFont font;            // Body text.
    QFont codeFont;
    // How paragraphs, list items and quotes reach the right edge (headings,
    // tables, code, algorithms and centred text do not).
    justify::Mode justify = justify::Mode::Off;
    qreal lineHeight = 1.6; // Share of the font's own line height, for text (VisualView works it out from the font-size setting).
    // Of code, a multiple of its font's size (key::lineSpacing); 0: the font's own.
    qreal codeLineHeight = 0;
    qreal width = 600;
    qreal devicePixelRatio = 1;
    QString mermaidTheme;
    // For printing: a diagram's own dark theme is drawn light (the setting's
    // is swapped by the caller, in mermaidTheme).
    bool diagramsOnPaper = false;
    // The text size of diagrams, in the diagram's units (pixels at 100 %): what
    // the user's setting is in the units this context lays out in, 0 for the
    // diagram theme's own size. A diagram's own init line overrides it.
    qreal diagramFontSize = 0;
    // The least size a diagram's text is drawn at, in pixels (0: none). A
    // diagram is not shrunk to the column past it: one that is then wider
    // than the column keeps that width and the view scrolls it sideways
    // (see contentWidth). Pictures and formulas are fitted as before. The
    // views set it; printing does not (a page cannot scroll).
    qreal diagramTextFloor = 0;
    // The view's zoom (1 at 100 %). A diagram is drawn for 100 %, so it is
    // enlarged by this much, as the text around it is, before it is fitted
    // to the column. Printing leaves it at 1.
    qreal diagramZoom = 1;
    // The user agreed to download the pictures this block names with http(s)
    // addresses; otherwise they show as missing and nothing is requested.
    PicturePolicy pictures;
    bool allowRemoteImages = false;
    // With allowRemoteImages, false shows only the pictures already
    // downloaded (printing): nothing is requested and nothing is pending.
    bool requestRemoteImages = true;
    // The box a picture or diagram fits (formulas are not figures): no wider
    // than figureWidth (0: no limit but the column) and no higher than
    // figureHeight (0: no limit), and never enlarged past its own size.
    qreal figureWidth = 0;
    qreal figureHeight = 0;
    // What the user made of this block's figures: how large each is relative
    // to its fitted size, by its id and which of the block's figures of that
    // id it is (FigureIndex::scalesAt gives them for a place in a document).
    FigureScales figureScales;
    // Read mode: a display formula keeps its size when it is wider than the
    // column, and a block that is one table fits the column as a browser
    // fits one (long text wraps, words and formulas stay whole, short columns
    // keep their width) and keeps its natural width only when even its
    // narrowest layout is wider than the column (see
    // RenderedBlock::contentWidth); the view scrolls those sideways.
    // Everywhere else they are fitted to the width.
    bool overflow = false;
    // Big picture files (a million pixels or more) are read on a worker
    // thread: until one is in, the block keeps its room blank and is pending
    // (RenderedBlock::isPending), and DiagramNotifier::ready says when it is
    // in. Otherwise they are read when the block is made.
    bool picturesLater = false;
    // Downloads kept for making the block again (printing); null: none.
    std::shared_ptr<KeptDownloads> keptDownloads;
    // The block is a group of pictures (figures::pictureGroups; of several
    // paragraphs, their HTML in one block): they are laid out together, as
    // this says, instead of as text. Not if all of them are lower than two
    // lines of text (a line of badges): then as any other block. The box of
    // figures and the user's sizes of them (figureScales) do not count then.
    struct Together
    {
        PicturesTogether how = PicturesTogether::SideBySide;
        qreal size = 1; // GroupChoice::size
        int large = 0;  // OneLarge: the one shown large, from 0.
        // Of each picture: the text under it, and its line in the block.
        QStringList descriptions;
        std::vector<int> lines;
        // Between two paragraphs, where they are shown as text after all.
        qreal paragraphGap = 0;
        // Laid out already (printing: together::layOutOnPaper), whatever `how`
        // says: the pictures are drawn there, without the text under them.
        std::shared_ptr<const together::Layout> places;
        // With them: how wide a picture may be alone. On paper it has as many
        // pixels as it would have then.
        qreal columnWidth = 0;
    };
    std::optional<Together> together;

    // Printing's choices (the views keep these defaults). Code boxes: long
    // lines wrap; or keep their lines whole, the box as wide as the longest
    // (see RenderedBlock::contentWidth, which printing shrinks to the
    // column); or are cut off at the box's edge.
    enum class CodeLines { Wrap, Shrink, Cut };
    CodeLines codeLines = CodeLines::Wrap;
    // Fenced and indented code: each line's number in a gutter, from 1 (the
    // fences are not counted).
    bool codeLineNumbers = false;
    bool codeColors = true;  // Syntax colours; false: all in the text colour.
    bool codeShading = true; // The box's background.
    // Text sizes in pixels; 0: from the body font as the Visual view sizes
    // them (headings by headingScale; footnotes 0.9 times; tables as the
    // body).
    qreal heading1Pixels = 0;
    qreal heading2Pixels = 0;
    qreal heading3Pixels = 0;
    qreal heading4Pixels = 0; // Levels 4 to 6
    qreal tablePixels = 0;
    qreal footnotePixels = 0;
    // A block that is one table (with overflow): each cell's text on one
    // line, the table as wide as that takes whatever the width (see
    // contentWidth); with equal columns, each as wide as the widest.
    bool tableOneLine = false;
    bool tableEqualColumns = false;
    // With tableOneLine: the most the first column and each other column
    // may take (pixels, its padding included; 0: no limit). A wider one is
    // that wide, its text wrapped (a word longer than the line broken).
    qreal tableFirstColumnMost = 0;
    qreal tableColumnMost = 0;
    // Pictures and diagrams fill the box (figureWidth, else the width),
    // enlarged if they are smaller.
    bool figureFill = false;
    // The block is the summary of a foldable section (folding::detailsBlock):
    // its text stands to the right of a chevron. Printing has None.
    enum class Arrow { None, Open, Closed };
    Arrow arrow = Arrow::None;
    // The block is in an open foldable section, or in one in another: how
    // far it stands to the right of the column's left edge (see
    // sectionIndent). It takes what is left of the width, and all places it
    // gives out and takes stay relative to the column's left edge.
    qreal indent = 0;
};

// What to highlight in a block: ranges of rendered-text characters (for code,
// source characters), or for images (math, diagrams) the whole picture.
struct RenderedSelection
{
    QList<QPair<int, int>> ranges;
    bool whole = false;
    // A list item rendered on its own (RenderedBlock::createItem): the
    // selection runs on into the next item (Qt marks the end of the item's
    // last line then), and comes from an item before (its marker shows
    // selected).
    bool runsOn = false;
    bool markerSelected = false;
    // A chip (RenderedBlock::createChip): the pointer is over it, or the
    // caret is on it.
    bool hot = false;
    bool caretOn = false;
    // A note box: the selection takes in the line its label stands for.
    bool label = false;
    bool isEmpty() const { return ranges.isEmpty() && !whole && !runsOn && !markerSelected && !label; }
};

// Diagrams render on a worker thread (they can take a while);
// ready is emitted on the GUI thread when one has finished, after which
// RenderedBlock::create returns it. Blocks created before show the source.
// Big picture files read on a worker thread (RenderContext::picturesLater)
// say they are in by the same signal.
class DiagramNotifier : public QObject
{
    Q_OBJECT

public:
    static DiagramNotifier &instance();

    // Before pictures are decoded on the thread pool: when the application
    // goes, they are waited for first. Qt splits work on a large image among
    // threads of its own, which QGuiApplication deletes before the pool is
    // waited for (~QCoreApplication): a worker still at it would crash.
    static void finishWorkBeforeTheApp();

    // For tests: diagrams rendered so far, and the size of the cache holding them.
    static int renderCount();
    static void setCacheLimitKiB(int kib);
    // For tests: renders called off so far (their result thrown away), and
    // how long a render nobody waits for goes on before it is (milliseconds;
    // see RenderedBlock::m_diagramWanted).
    static int cancelledCount();
    static void setAbandonedRenderGraceMs(int ms);
    // For tests: how long after a render that ran out of time the views are
    // told to ask for it again (milliseconds; it is tried once more).
    static void setOutOfTimeRetryMs(int ms);
    // For tests: renders under way (or done, their result not yet taken).
    static int pendingCount();

Q_SIGNALS:
    void ready();
};

class RenderedBlock
{
public:
    enum class Kind { Rich, Code, Image, Empty, Chip };

    static std::unique_ptr<RenderedBlock> create(const core::Block &block, const QString &source,
                                                 const RenderContext &context);

    // RenderContext::indent of a block with this many open foldable sections
    // around it: a step for each, the deepest ones alike so that narrow
    // columns keep room for the text.
    static qreal sectionIndent(int depth);
    // The one the block was made with.
    qreal indent() const { return m_indent; }

    // A code box too long to highlight (code, front matter, a block too heavy
    // for rich text: see create) can be made in parts of partLines source
    // lines instead, painted one under the other, so that a view lays out
    // and keeps only the parts it shows. Together they look like the box.
    static constexpr int partLines = 200;
    // Longer diagrams the core refuses (MAX_SOURCE_BYTES of core/src/mermaid.rs
    // and graphviz.rs).
    static constexpr int diagramMaxBytes = 100 * 1024;
    // Whether create() makes such a box of the block with this much source.
    static bool isLongCodeBox(const core::Block &block, qsizetype sourceChars);
    // Part::error of such a box: of a diagram, too large to be drawn.
    static QString partsError(const core::Block &block);
    // For tests: off, isLongCodeBox() says no (views make every box whole).
    static void setPartsEnabled(bool on);
    // For tests: off, a table's grid is drawn by Qt's rich text as it is
    // where the renderer cannot draw it itself (see OwnGrid), to compare.
    static void setOwnTableGridEnabled(bool on);
    // Whether the box wraps its lines anywhere; decided on its whole source.
    static bool wrapsAnywhere(const QString &source);
    struct Part
    {
        bool first = true; // Has the top of the box.
        bool last = true;  // Has the bottom.
        bool wrapAnywhere = false;
        bool strip = false; // The box is a collapsible block (see stripHeight()).
        QString error;      // Under the last part: why it is not drawn as what it is.
    };
    // A part, from the lines of the source it covers.
    static std::unique_ptr<RenderedBlock> createPart(const QString &source, const Part &part,
                                                     const RenderContext &context);
    // One top-level item of a list, alone: `block` is its HTML in its list's
    // tags (<ul><li>...</li></ul> or <ol>...), and it renders as it does in
    // the whole list, except that its marker (bullet or number) is left to
    // paintItemMarker(), so that items renumber without rendering again.
    // Its height is the item's own: itemAdvance() adds the space down to the
    // next item. A view shows a long list so, an item a row (VisualView).
    static std::unique_ptr<RenderedBlock> createItem(const core::Block &block, const QString &source,
                                                     const RenderContext &context);
    // Rich text from character `position` of its rendered text on (a
    // paragraph whose start is laid out elsewhere, narrower: printing's text
    // beside a picture); null for other blocks.
    static std::unique_ptr<RenderedBlock> createFrom(const core::Block &block, const QString &source,
                                                     const RenderContext &context, int position);
    // Rich text: the character the laid-out line whose top is at or after y
    // (relative to the block's top-left) starts with; none if no line is.
    std::optional<int> lineStartBelow(qreal y) const;
    // Rich text: the top of the line of each link whose address starts with
    // `prefix` (relative to the block's top-left), with the address, in order.
    QList<std::pair<QString, qreal>> anchorTops(const QString &prefix) const;
    // What a collapsed table, figure, equation or code block shows instead of
    // itself: a rounded box with its label and, after it in the secondary
    // text colour, a detail (see folding::chipText), elided to the width.
    struct ChipInfo
    {
        QString label;
        QString detail;
    };
    static std::unique_ptr<RenderedBlock> createChip(const ChipInfo &info, const RenderContext &context);
    // The chip's box, relative to the block's top-left (Kind::Chip only).
    QRectF chipRect() const { return m_chipRect; }
    // The height of the strip a view shows over a table, picture, diagram,
    // equation or code box (not a list's item) when pointed at (see
    // VisualView::paintStrip); 0 for other blocks. The block keeps no room
    // for it: the view draws it over the space between it and the block
    // above (and the block's own top edge, if that space is lower), so these
    // blocks are spaced as paragraphs are, and nothing moves when it shows.
    qreal stripHeight() const { return m_strip; }
    static qreal stripHeight(const RenderContext &context);
    // A summary (RenderContext::arrow): how far down from the block's top a
    // click opens or closes the section; 0 for other blocks.
    qreal summaryHeight() const;
    // How wide the block is when it is wider than the column it was made for
    // (a formula, or a table that cannot be narrower, with
    // RenderContext::overflow; a diagram kept from shrinking by
    // RenderContext::diagramTextFloor); else the column's
    // width. A wide block has room for a thin scrollbar under it (see
    // scrollTrack); a viewer shows all of it (see contentSize). With the
    // indent, as the column's width.
    qreal contentWidth() const { return m_indent + (m_contentWidth > 0 ? m_contentWidth : m_width); }
    // The track of that scrollbar for a column `width` wide, relative to the
    // block's top-left; null for a block that is not wider.
    QRectF scrollTrack(qreal width) const;
    // Its thumb on a track, for a block `content` wide shown from `offset`.
    static QRectF scrollThumb(const QRectF &track, qreal content, qreal offset);
    // The scrollbar as the style's own: `hot` while it is dragged.
    static void paintScrollBar(QPainter &painter, const QRectF &track, qreal content, qreal offset, bool hot);
    // The block without the room under it for a scrollbar and the gap after
    // it: its width (contentWidth) and height, as a window that shows the
    // whole of it needs. Painted by paintContent.
    QSizeF contentSize() const;
    // paint() with the content's top-left at `topLeft`, and the block as wide
    // as contentWidth(); points for hitTest() are relative to that top-left.
    void paintContent(QPainter &painter, const QPointF &topLeft, const RenderedSelection &selection = {}) const;
    // Whether the text of a table or rich text is under a point relative to
    // the block's top-left (not its padding, borders or the space around).
    bool textAt(const QPointF &point) const;
    // The chevron of chips, strips and headings, pointing right (collapsed)
    // or down, centred on `center`.
    static void paintChevron(QPainter &painter, const QPointF &center, bool open, const QColor &color);
    // Text in the secondary colour of the style (the disabled text colour,
    // etched on themes that etch it); `rect` as for QPainter::drawText.
    static void drawSecondaryText(QPainter &painter, const QRectF &rect, int flags, const QString &text);
    // How far below this item's top the next item starts in the whole list
    // (its margins and the next item's, as Qt's layout spaces them), or for
    // the last item (next null) where the list ends.
    qreal itemAdvance(const RenderedBlock *next) const;
    // Whether the item renders as it does in the whole list: one marker, on
    // its first line (Qt drops an empty item, starts an item that opens
    // with a list without a marker and numbers each line of a code block
    // that opens one). Views render a list with others whole.
    bool isRegularItem() const { return m_item.regular; }
    // Draws the item's marker as Qt draws it in the whole list: a bullet, or
    // `number` of an ordered list; `selected` as when a selection from an
    // item before runs over it.
    void paintItemMarker(QPainter &painter, const QPointF &topLeft, bool ordered, int number, bool selected) const;
    // The distinct http(s) addresses of the pictures an HTML block asks Qt for
    // when it is laid out and painted (entities and styles decoded by Qt
    // itself), whether or not downloads are allowed. Nothing is requested.
    static QStringList remoteImages(const core::Block &block, const RenderContext &context);
    // False if remoteImages() is sure to be empty without laying the block
    // out (it has no picture, background or style at all). Quick.
    static bool mayAskForPictures(const core::Block &block);
    // For tests: how many blocks remoteImages() laid out.
    static int remoteImageScanCount();
    // The http(s) addresses of the pictures this block asked for when it was
    // made (rich text; empty for other blocks).
    QStringList remoteUrls() const;

    Kind kind() const { return m_kind; }
    qreal height() const { return m_height; }
    void paint(QPainter &painter, const QPointF &topLeft, qreal width, const RenderedSelection &selection = {}) const;

    // Character position in the rendered text at a point relative to the
    // block's top-left, or -1. For code the position is in the source text.
    int hitTest(const QPointF &point) const;
    // The same, but the caret at the position returned is drawn on the line
    // the point is on: a line that ends in a divided word (justified text)
    // ends where the next one starts, which hitTest() returns there.
    int hitTestInLine(const QPointF &point) const;
    QString anchorAt(const QPointF &point) const;
    QString renderedText() const;
    // For tests: how its paragraphs are justified.
    justify::Mode justification() const { return m_justify; }
    // Where a caret before character `position` of the rendered text (code:
    // of the source) is drawn, relative to the block's top-left; none for
    // pictures and empty blocks.
    std::optional<QRectF> caretRect(int position) const;
    // The last laid-out line of the text (where it ends), relative to the
    // block's top-left; none for pictures and empty blocks.
    std::optional<QRectF> lastLineRect() const;
    // The [start, end) of the laid-out line holding `position`.
    std::pair<int, int> lineAt(int position) const;
    // Something still arriving: a diagram rendering (shown as its
    // source for now), a formula rendering (shown as a placeholder), or remote
    // pictures downloading (shown as missing).
    bool isPending() const { return m_pending; }
    // True when one or more formulas in this block are still rendering.
    bool hasPendingMath() const { return !m_pendingMathKeys.isEmpty(); }
    // True when a non-math async item (diagram, remote image, big local
    // picture) is still pending.
    bool hasPendingOther() const { return m_pendingOther; }
    // Cache keys ("i|<tex>" / "d|<tex>") of formulas this block waits on.
    const QSet<QString> &pendingMathKeys() const { return m_pendingMathKeys; }
    // Keeps this block's pending formulas wanted (see diagramWanted()).
    const QList<std::shared_ptr<void>> &mathWanted() const { return m_mathWanted; }
    // While its diagram is drawn: what keeps the drawing wanted. Whoever
    // waits for it without keeping this block (a picture's own tab) holds
    // it, or the drawing is called off as no one's (see m_diagramWanted).
    std::shared_ptr<void> diagramWanted() const { return m_diagramWanted; }

    // A cell of the one pipe table a block of rich text is (see
    // tableCells): its row (0 is the header) and column, and its rectangle
    // relative to the block's top-left.
    struct TableCellHit
    {
        int row = -1;
        int col = -1;
        QRectF rect;
    };
    // The table's size, or (0, 0) if the block is not exactly one table (text
    // around it, two tables, a table in a table).
    QSize tableCells() const;
    // The cell at a point relative to the block's top-left, if it is in the table.
    std::optional<TableCellHit> tableCellAt(const QPointF &point) const;
    // The rectangle of a cell, relative to the block's top-left.
    std::optional<QRectF> tableCellRect(int row, int col) const;
    // Where the cells' edges are, relative to the block's top-left: the left
    // edge of each column and the right edge of the last (cols + 1 values),
    // the top of each row and the bottom of the last (rows + 1 values). Made
    // once, so pointing at a table is cheap; null if the block is not one
    // table.
    struct TableGrid
    {
        std::vector<qreal> xs;
        std::vector<qreal> ys;
        int cols() const { return int(xs.size()) - 1; }
        int rows() const { return int(ys.size()) - 1; }
        // The column or row holding a coordinate, clamped to the table's.
        int colAt(qreal x) const;
        int rowAt(qreal y) const;
    };
    const TableGrid *tableGrid() const;

    // A picture the viewer can enlarge: a local file (path), a downloaded
    // one (url), or a generated one (math, diagram; both empty).
    struct Picture
    {
        QString title;
        QString path;
        QString url;
    };
    // The picture at a point relative to the block's top-left; cheap.
    std::optional<Picture> pictureAt(const QPointF &point) const;
    // The first picture it shows (a diagram's or an equation's own), if any.
    std::optional<Picture> firstPicture() const;
    // All the pictures it shows, in order (a diagram or equation: its own).
    std::vector<Picture> pictures() const;
    // It at full size; null if it cannot be read. A diagram's is a picture
    // of its shapes no larger than diagramPreviewSide on its longer side
    // (the viewer draws the shapes, pictureDrawingSize() big at 100 %).
    QImage pictureImage(const Picture &picture) const;
    // A picture file's version (its time and size), for pictureImage() to be
    // read again only when it changes; empty for other pictures.
    static QString pictureVersion(const Picture &picture);
    static constexpr qreal diagramViewerScale = 3;
    static constexpr int diagramPreviewSide = 1024;
    // A diagram's shapes (null for other blocks), for the viewer to draw at
    // any zoom, and their size there at 100 %: diagramViewerScale times the
    // diagram's (empty for other blocks).
    std::shared_ptr<const DiagramDrawing> pictureDrawing() const;
    QSizeF pictureDrawingSize() const;
    // A formula of the block: a display formula that is the whole block
    // (index -1), or one in its text, counted from its start.
    struct Formula
    {
        int index = -1;
        QString tex; // As written, without the dollar signs.
        bool display = false;
        std::shared_ptr<const math::Formula> shapes; // (May be pending.)
        // Its size at 100 % in the viewer, and what draws it into a
        // rectangle there, sharp at any zoom.
        QSizeF viewerSize() const;
        std::function<void(QPainter &, const QRectF &)> draw() const;
        QImage preview() const; // No larger than diagramPreviewSide.
        qreal scale = 1; // Of its layout's size, as shown.
    };
    // The one at a point relative to the block's top-left, if any.
    std::optional<Formula> formulaAt(const QPointF &point) const;
    std::optional<Formula> formula(int index) const;
    int formulaCount() const; // In its text.

    // The table at a point relative to the block's top-left (the outer one of
    // tables in tables), to copy: where it is in the block, and its cells.
    struct CopiedTable
    {
        QRectF rect;
        std::function<TableText()> text; // (Reads the block: use it while that is there.)
    };
    std::optional<CopiedTable> tableAt(const QPointF &point) const;

    // The decoded figures the block already holds, at their rendered sizes.
    QList<QImage> picturePreviews() const;

    // The pictures and diagrams of the block (not formulas), each in the box
    // of RenderContext::figureWidth and figureHeight, scaled by what the user
    // made of it (RenderContext::figureScales).
    struct Figure
    {
        QRectF rect;           // Relative to the block's top-left.
        int index = 0;         // Among the block's figures, in order.
        QString id;            // As RenderContext::figureScales has it...
        int nth = 1;           // ... and which of this id it is in the block.
        qreal percent = 100;   // Its width as a part of the picture's own, in per cent.
        qreal factor = 1;      // Relative to the fitted size.
        qreal maxFactor = 1;   // The most that keeps it within the column (less the indent).
        qreal fittedWidth = 0; // What it measures when fitted.
    };
    std::vector<Figure> figures() const;

    // A group laid out as RenderContext::together says (its figures() have
    // the size of the whole group as their factor, and in "One Large" only
    // the large one has a fitted width).
    bool isPictureGroup() const { return m_group != nullptr; }
    // The picture of the group at a point, from 0, or -1; `small`: it is one
    // of the small ones of "One Large".
    int groupPictureAt(const QPointF &point, bool *small = nullptr) const;
    // How many pictures the group has (another block: 1), and one of them
    // (none: it cannot be opened, see pictures()).
    int groupCount() const;
    std::optional<Picture> groupPicture(int index) const;
    // The next size of the group in that direction (-1, 1) that shows; none
    // if there is none.
    std::optional<qreal> nextGroupSize(int direction) const;
    // It for a place `width` wide (printing); null if it cannot be read.
    QImage groupImage(int index, qreal width) const;
    // The size each picture of a block of nothing else has (as the HTML sets
    // it, else its own), without reading the pictures; empty: not known. With
    // RenderContext::requestRemoteImages the missing ones are downloaded.
    static std::vector<QSizeF> pictureSizes(const core::Block &block, const RenderContext &context);
    // A picture of the group is still read from its file, seen by paint():
    // DiagramNotifier::ready says when to paint again.
    bool awaitsPictures() const;

    // The size a picture (of pictureAt) has in its file, as far as it is
    // known without reading it whole; empty for others. And that picture
    // `width` wide (no wider than it is); null, with *waiting set, if it is
    // read on a worker first (DiagramNotifier::ready).
    QSize pictureOwnSize(const Picture &picture) const;
    QImage pictureFitted(const Picture &picture, qreal width, qreal devicePixelRatio, bool *waiting) const;
    // Where the picture at a point is, relative to the block's top-left.
    QRectF pictureRectAt(const QPointF &point) const;

    // False if the Markdown source is sure to have no picture or diagram.
    static bool mayHaveFigure(const QString &source);
    // The text size of a diagram that does not tell its own (and the
    // setting is automatic): the one diagram themes use.
    static constexpr qreal defaultDiagramTextSize = 14;
    // The least factor of a figure, and the step the − and + of its bar take.
    static constexpr qreal minFigureFactor = 0.1;
    static constexpr qreal figureStep = 0.1;

    // For tests: picture files read (and decoded) from disk so far.
    static int pictureFileReads();
    // Forgets the pictures kept for later renders (decoded, scaled, their
    // sizes), for when no document shows any.
    static void releasePictureCaches();
    // For tests: pictures carried in documents (data:) decoded so far.
    static int dataPictureDecodes();
    // How many KiB of decoded picture files are kept for later widths (and
    // forgets the ones kept). Set from key::pictureCacheMiB by MainWindow.
    static void setDecodedPictureLimitKiB(int kib);
    // For tests: blocks shown as their source because rich text would take
    // too long to lay them out, and a switch for those limits (and the
    // code box's: no highlighting of huge text, wrapping anywhere).
    static int guardedBlockCount();
    static void setLayoutGuardEnabled(bool on);
    // Lays Mermaid diagrams out with the library the hidden setting
    // key::mermaidRenderer names from now on. Read once, at start (main):
    // diagrams already drawn stay cached as they are.
    static void useMermaidRendererSetting();

    // Memory use in KiB (about, but not under), for caches.
    int cost() const;
    // Bytes of decoded pictures in the rich text the block holds now, and
    // of its diagram's drawing (shared with the diagrams' cache, which may
    // have let it go).
    qsizetype heldPictureBytes() const;
    // Lets the pictures in the rich text go that can be read again as they
    // were (files and pictures carried in the document, not downloads):
    // each is read again, from the picture caches or its file, when it is
    // next drawn. The layout stays as it is. Returns the bytes let go.
    qsizetype releasePictures();

    // The block for a column of another width (RenderContext::width) or font
    // size (RenderContext::font and codeFont, the same but for the size; the
    // rest of the context as it was made with), made by laying the same
    // text out again rather than from the start: text and tables, code
    // boxes and their parts. False, and the block as it was, when more than
    // the layout depends on the width (pictures and figures fit the column,
    // formulas shrink to it) or the block is quick to make again (pictures,
    // formulas, diagrams, chips): create() it. For a new font size also
    // false for text that sets sizes of its own (headings, footnotes, font
    // sizes and em lengths in the HTML): it is made again.
    bool reflow(const RenderContext &context);

    // Where source lines start in the rendering: (line offset from the
    // block's first line, y from the block's top), ascending by line. Code
    // has every line; rich text has the table rows, list items, paragraphs
    // and headings the renderer marked with "vn-line:N" anchors. Line 0 (the
    // top) is left out; the rest is interpolated.
    using LineAnchor = std::pair<int, qreal>;
    const std::vector<LineAnchor> &lineAnchors() const { return m_lineAnchors; }

    // Where read mode (md::ReadFlow) may break the block between two columns,
    // from its top, in whole pixels: the tops of its visual lines (a table:
    // of its rows), and the legal cuts by the rules of md::paragraphCuts,
    // codeCuts and tableCuts (rich text also breaks between its paragraphs
    // and list items, but not inside a table; a table also between the lines
    // of a tall row, where no cell has a line across). Pictures have neither. Made
    // once, when first asked for.
    struct Breaks
    {
        QList<int> lineTops;
        QList<int> cuts;
        bool table = false;  // The block is one table (see tableGrid).
        int headerTop = 0;   // Its header row, repeated over a part of it
        int headerHeight = 0; // that goes on in another column.
        QColor lineColor;     // Of the table's lines: closes a part of it cut off.
    };
    const Breaks &breaks() const;

private:
    std::optional<Picture> pictureOfSource(const QString &source) const;
    static std::unique_ptr<RenderedBlock> create(const core::Block &block, const QString &source,
                                                 const RenderContext &context, bool item);
    static std::unique_ptr<RenderedBlock> build(const core::Block &block, const QString &source,
                                                const RenderContext &context, bool item);
    // `code`: fenced or indented code (numbered with RenderContext::codeLineNumbers).
    static std::unique_ptr<RenderedBlock> codeBox(std::unique_ptr<RenderedBlock> result, const QString &source,
                                                  const RenderContext &context, bool code = false);
    QPointF contentOffset() const;
    // The context without its indent, for what the indent leaves of the
    // width; and the indent put before the block made so.
    static RenderContext indented(const RenderContext &context);
    void setIndent(qreal indent);
    // An algorithm (folding::isPseudocode) typeset by the core: its margins,
    // and its rules and line numbers, which paint() draws.
    void appendError(); // m_error, under a code box's text
    void layOutAlgorithm(QTextDocument *doc, const QString &html, const RenderContext &context);
    void paintAlgorithm(QPainter &painter, qreal width) const;
    // Of a picture block (Kind::Image), in logical pixels.
    QSizeF pictureSize() const;
    QTextTable *theTable() const;
    // A note box (core::Block::note): its tint, line, icon and label.
    void paintNote(QPainter &painter, const QPointF &topLeft, qreal width, bool selected) const;
    QFont noteFont() const;
    qreal noteLabelHeight() const;
    // The width the text of the block is laid out in, for a block this wide.
    qreal textWidthIn(qreal width) const;
    // The lines and backgrounds of a table's cells, drawn here instead of by
    // Qt (see the source); null for other blocks.
    struct OwnGrid;
    void collectLineAnchors(int sourceLines);
    // A group of pictures (RenderContext::together); see the source.
    struct Group;
    void paintGroup(QPainter &painter, const QPointF &topLeft, const RenderedSelection &selection) const;
    // Rich text: lays m_doc out m_width wide, justified if m_justify says so.
    void layOutText();

    Kind m_kind = Kind::Empty;
    std::unique_ptr<QTextDocument> m_doc;
    // Justified text (see JustifiedText): the document has line breaks and
    // hyphens the text has not. Positions given out and taken are the
    // text's; only m_justified turns them into the document's.
    justify::Mode m_justify = justify::Mode::Off;
    JustifiedText m_justified;
    // A display formula, drawn m_formulaScale times its layout size.
    std::shared_ptr<const math::Formula> m_formula;
    qreal m_formulaScale = 1;
    QString m_tex; // As written.
    // Its \tag, if any: drawn flush right, at its own scale.
    std::shared_ptr<const math::Formula> m_tag;
    qreal m_tagScale = 1;
    bool m_tagBelow = false; // In a line under the formula, not beside it.
    // A diagram, drawn m_diagramScale times its own size; for previews, the
    // device pixel ratio it was made for.
    std::shared_ptr<const DiagramDrawing> m_diagram;
    // While its diagram is being drawn: held by each block waiting for it.
    // When none holds it any more (the block was edited, its view or print
    // closed) and none asks for it again soon, the render is called off.
    std::shared_ptr<void> m_diagramWanted;
    // While formulas in this block are being drawn: keeps their requests alive.
    QList<std::shared_ptr<void>> m_mathWanted;
    QSet<QString> m_pendingMathKeys;
    qreal m_diagramScale = 1;
    qreal m_diagramRatio = 1;
    QString m_error;
    qreal m_height = 0;
    qreal m_width = 0; // Of the column it was made for, less the indent.
    qreal m_indent = 0; // RenderContext::indent
    qreal m_contentWidth = 0; // See contentWidth(); 0: the column's.
    qreal m_scrollRoom = 0;   // Under a wide block, for its scrollbar.
    qsizetype m_pictureBytes = 0; // Of the pictures in the rich text.
    QString m_diagramCode; // Diagram source; null for other blocks.
    bool m_centered = false;
    bool m_pending = false;
    bool m_pendingOther = false;
    Figure m_diagramFigure; // Of a diagram (m_diagramCode not null), without its rectangle.
    Part m_part; // Of a code box; the whole box by default.
    bool m_reflows = false;   // See reflow().
    bool m_followsFont = false; // Rich text whose HTML sets no size (see reflow()).
    QFont m_font, m_codeFont;   // The fonts it was laid out with.
    bool m_fitsTable = false; // The block is a table fitted to the column (RenderContext::overflow),
    QVariant m_tableConstraints; // and its column widths before.
    int m_sourceLines = 0;    // Of a code box, for its line anchors.
    // Of a code box, as RenderContext's printing choices made it: the width
    // of its line numbers' gutter (0: none), the lines (QTextBlocks)
    // numbered from 1, whether long lines are cut off, and its background.
    qreal m_gutter = 0;
    int m_numberFrom = 0;
    int m_numberTo = 0;
    bool m_cutLines = false;
    bool m_shaded = true;
    qreal m_strip = 0; // See stripHeight().
    // Of an algorithm (see layOutAlgorithm): its rules' thickness, the space
    // between them and the text, the right edge of its line numbers, where
    // the text starts after them, how far a level is moved in, and how far
    // into a level its vertical line is.
    struct Algorithm
    {
        bool made = false;
        qreal heavy = 0;
        qreal light = 0;
        qreal pad = 0;
        qreal numberRight = 0;
        qreal gutter = 0;
        qreal step = 0;
        qreal bar = 0;
        bool bars = true; // Vertical lines down the blocks.
        std::set<std::pair<int, int>> feet; // Of those lines: under which line, for which level.
    } m_algorithm;
    int m_note = 0;         // core::Block::note
    qreal m_noteLabel = 0;  // The height of its label's line.
    bool m_onPaper = false; // Printed: with a line all around.
    RenderContext::Arrow m_arrow = RenderContext::Arrow::None;
    QRectF m_chipRect;
    QFont m_chipFont;
    QString m_chipLabel;
    QString m_chipDetail; // Elided to fit.
    // Of an item made by createItem: its list (in m_doc), whose marker style
    // was taken off for paintItemMarker, and its outer margins.
    struct Item
    {
        bool made = false;
        bool regular = false;
        QTextList *list = nullptr;
        int style = 0; // QTextListFormat::Style
        qreal topMargin = 0;
        qreal bottomMargin = 0;
    } m_item;
    std::vector<LineAnchor> m_lineAnchors;
    mutable QString m_renderedText; // Cached; null until asked for.
    mutable std::optional<std::optional<TableGrid>> m_tableGrid; // Empty until asked for.
    mutable std::optional<Breaks> m_breaks; // Empty until asked for.
    std::shared_ptr<OwnGrid> m_ownGrid;
    std::shared_ptr<Group> m_group;
};

// The picture in downloaded bytes, or null: also for an SVG that names a
// file on another machine, which the SVG plugin would open by itself, or that
// would take too long to draw (the rules for local SVG files). Any thread.
// `directory` is the folder of the file the bytes are from, if they are a
// file's: only then may an SVG among them show pictures of this machine.
QImage decodePicture(const QByteArray &data, const PicturePolicy &policy = {}, const QString &directory = {});
int rareDecoderAttempts();

} // namespace vn
