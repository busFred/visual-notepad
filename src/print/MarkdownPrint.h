// Printing a Markdown file as the Visual view shows it: each block rendered
// by RenderedBlock for the width of a column, on white paper in the default
// theme's colours, and laid out in pages of one or two columns by read mode's
// rules (md::ReadFlow): a heading does not end a column, a table breaks
// between its rows and repeats its header, a picture moves whole to the next
// column, blank space is dropped at the top of a column.
//
// Figures (pictures on their own and Mermaid diagrams) and tables are items
// (items()): numbered and captioned if asked, each with its own choices
// (ItemChoices). A figure is sized (as in the Visual view, a part of the
// line, the whole line) and placed (where it is, at the top or bottom of a
// column, on a page of its own); a narrow one has the text beside it; one
// that does not fit the room left is drawn up to 15% smaller to stay, else
// moves on (the text after it filling the room if it is numbered, so that
// the paragraph before it can say where it went: "(Figure 2)"). A table
// takes its width with each cell on one line: as it is if it fits the line,
// else wider into the side margins, else smaller, else on a sideways page
// of its own, else its columns split over pages. Footnotes go at the end or
// at the foot of the column that first refers to them. The space between
// blocks may stretch or shrink a little to fill columns (Options::fitPages).
//
// Pictures that stand together (figures::pictureGroups) are groups()
// (Options::picturesTogether, and each group's own ItemChoices): printed as
// if each stood alone, or side by side in rows, as one figure with lettered
// parts, which pages break between its rows only.
#pragma once

#include "markdown/FigureIndex.h"
#include "markdown/Folding.h"
#include "markdown/ReadFlow.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"

#include <QHash>
#include <QImage>
#include <QList>
#include <QMarginsF>
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QString>
#include <QUrl>

#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace vn {
class KeptDownloads;
class RenderedBlock;
struct RenderContext;
namespace core {
struct Block;
}
}

namespace vn::print {

class MarkdownSource : public PageSource
{
public:
    // A figure or table of a whole document, for printing a selection of it
    // (Options::documentItems).
    struct DocumentItem
    {
        QString id;        // Item::id
        QString earlierId; // A picture's id as it was made before (Item::id); else empty
        int firstLine = 0; // Source lines (0-based)
        int lastLine = 0;
        QString sourceHash; // Of its block's source
        int part = 0;       // Which picture of its block it is (Item::part)
        bool operator==(const DocumentItem &) const = default;
    };

    struct Options
    {
        // The text is a diagram file: all of it is one diagram.
        folding::DiagramLanguage diagram = folding::DiagramLanguage::None;
        // The text is a part of a document (a selection): how that has its
        // algorithms look (core::algorithm_style).
        quint8 algorithmStyle = 0;
        int columns = 1;            // 1 or 2
        bool linkAddresses = false; // A link's address after its text
        // Both edges of paragraphs straight, each weighed as a whole
        // (justify::Mode::Paragraph); not captions.
        bool justifyText = false;
        // The body text's size and the others' (TextSizes::resolved); the
        // header and footer are PageSetup's. 0 for the body: the Visual
        // view's text size.
        TextSizes sizes;
        // Code boxes (see RenderContext's printing choices).
        CodeLines codeLines = CodeLines::Wrap;
        bool codeLineNumbers = false;
        bool codeColors = true;
        bool codeShading = true;
        // Display equations numbered (1), (2), ... at the right of the column.
        bool numberEquations = false;
        // A new page before each heading of level 1, and at each thematic
        // break (---), which is not printed then.
        bool breakBeforeTopHeading = false;
        bool breakAtRules = false;
        FrontMatter frontMatter = FrontMatter::Visual; // Visual: as Preferences say
        bool taskBoxes = true;      // Task list items' boxes; false: left out
        QString baseDirectory;      // For pictures named by relative paths
        // The user agreed to this document's remote pictures: those already
        // downloaded print (nothing is downloaded for printing).
        bool rareImages = false;
        bool remoteImages = false;

        // Figures and tables (PrintSettings's): numbered (Figure 1, Table
        // 1); figures captioned with their descriptions (a picture's alt
        // text, a diagram's title); "(Figure N)" after the paragraph before
        // a numbered figure or table that moved away; narrow pictures with
        // the text beside them (one column only); each item's own choices.
        bool numberFigures = false;
        bool captions = true;
        bool mentionMoved = false;
        bool wrapNarrow = false;
        // Pictures that stand together: how those of a group with no choice
        // of its own print.
        PicturesOnPaper picturesTogether = PicturesOnPaper::FullSize;
        // For documentItems() of a text whose pictures may not be there (a
        // pack's, before they are in it): what may be a group is one,
        // whatever the sizes of its pictures.
        bool groupsOfAnySize = false;
        QList<ItemChoices> items;
        // What the user made of figures in the Visual view
        // (VisualView::figureScales), for FigureWidth::Automatic.
        FigureScales figureScales;
        // The paper as it lies and the margins of the content area on it,
        // and the least margins the printer can print in (QPageLayout::
        // minimumMargins; none for a PDF), in points: tables grow into the
        // side margins, and sideways pages are laid out on the paper. An
        // empty paper: not known (tables keep to the content area; a
        // sideways page is the content area turned).
        QSizeF paper;
        QMarginsF margins;
        QMarginsF printerMargins;
        // A display equation wider than the line goes on a sideways page of
        // its own (else it is drawn smaller).
        bool sidewaysEquations = false;
        // Footnotes at the foot of the column that first refers to each
        // (else where they are written, at the end); links' addresses as
        // footnotes, numbered after the document's (linkAddresses: after
        // the text instead).
        bool footnotesAtPageBottom = false;
        bool linkFootnotes = false;
        // A paragraph is not cut so that a line of it is alone at the foot
        // or the top of a column.
        bool avoidSingleLines = true;
        // Fit pages like LaTeX: the space between blocks is a little
        // flexible (md::Glue): a column's gaps tighten so that what follows
        // stays in it, and spread so that a column that ends because what
        // follows does not fit ends at its foot (not where the text ends,
        // nor at a forced break).
        bool fitPages = false;
        // Printing a selection of a document (see selectionText): the line of
        // the document its text starts on (0-based) and the document's items
        // (documentItems()). An item of the selection that is one of them,
        // with the same lines and source, takes its ids, so that it prints
        // with its choices; choices are matched by kind and source alone as
        // in the whole document.
        int documentLine = 0;
        std::optional<QList<DocumentItem>> documentItems;
        bool operator==(const Options &) const = default;
    };
    // Between a figure and the text beside it, and the most of the column a
    // figure may take and still be narrow (wrapped).
    static constexpr qreal wrapGap = 12;      // Points
    static constexpr qreal narrowShare = 0.5;
    // The least a figure is drawn at to stay where it is.
    static constexpr qreal leastShrink = 0.85;
    // Sideways pages' side margins: at least this far from the paper's edge.
    static constexpr qreal sidewaysMargin = 28.3465; // 1 cm
    // Between two columns, in points (a quarter of an inch).
    static constexpr qreal columnGap = 18;
    // Pictures side by side "while large enough" are no smaller than a
    // square of this side (points), by area: a picture 4 to 3 is then at
    // least 180 points (6.3 cm) wide, and the usual 10 point labels of a
    // chart made 6.4 inches wide print at about 4 points, which can still be
    // read. Two pictures of any usual shapes fit beside each other on
    // Letter and A4, three do not. How many pixels a picture has does not
    // count: it does not tell how large its text is (a chart saved for
    // print has four times those of one for the screen).
    static constexpr qreal largeEnough = 156;
    // And side by side whatever that does to the text in them, this.
    static constexpr qreal leastBeside = 85;
    // Between the pictures of a group, by GroupSpace.
    static constexpr qreal groupGaps[] = {5, 10, 20};

    // Lines from addedLine on (if not -1) are definitions added after a
    // selection (see selectionText): link definitions there add nothing to
    // the pages, not even the blank lines before them.
    MarkdownSource(const QString &text, const Options &options, int addedLine = -1);
    ~MarkdownSource() override;
    // Takes effect at the next paginate().
    void setOptions(const Options &options);
    const Options &options() const { return m_options; }

    // Blocks are rendered when the layout first reaches them, and only again
    // when what they depend on changed: the column's width or the options
    // (all of them); the column's height (those with pictures or diagrams,
    // which fit it); link addresses (those whose links get one); a diagram
    // or picture coming in (those that waited for one). The pages are the
    // same as if all were rendered again. (Blocks let go to keep at most
    // blockLimit are made again when painted, as they were.)
    void paginate(const QSizeF &size) override;
    void beginPaginate(const QSizeF &size) override;
    bool paginateMore(int milliseconds) override;
    bool isComplete() const override { return m_complete; }
    bool hasPageAt(int position) const override;
    int pageCount() const override;
    void paintPage(QPainter &painter, int index) const override;
    int pageAt(int position) const override;
    // The text of the first heading.
    QString documentTitle() const override { return m_title; }
    static QString titleOf(const QString &markdown);

    // Diagrams still being drawn (they print as their source until then),
    // or web pictures still downloading (missing until then), in the blocks
    // laid out so far.
    bool isPending() const;
    // A diagram or picture came in: the blocks waiting for one are made
    // again at the next paginate().
    void picturesArrived();
    // The web pictures still downloading, in the order of the document (with
    // Options::remoteImages, the pictures the user agreed to are requested
    // when their blocks are rendered).
    QList<QUrl> downloading() const;
    // How many of its diagrams are being drawn (on workers).
    int diagramsDrawing() const;
    // How many of its blocks are waiting on formulas being drawn.
    int mathDrawing() const;
    // Whether a web picture a block waits for is in (or failed) but the
    // block is not laid out again yet: RemoteImages says it is in a little
    // later (see picturesArrived).
    bool picturesIn() const;
    // Whether page `index` would be painted with a diagram not drawn yet: a
    // block let go and made again (as painting it makes it) once the
    // diagrams' cache had lost its drawing, which is drawn again on a
    // worker. Printing waits for it before painting the page.
    bool pageWaits(int index) const;
    // The blocks page `index` paints (rows by index, footnotes by -1 -
    // index): what pageWaits looks at. For tests, paintedKeys: those
    // painting the page asks for, sorted.
    QList<int> pageKeys(int index) const;
    QList<int> paintedKeys(int index) const;

    // What a selection of `document` (characters from..to) prints from: its
    // text, then what it needs from the rest of the document. Those are the
    // definitions of the footnotes it uses (and of those they use), in the
    // order it first uses them, so that they print after it numbered from 1,
    // and the document's link definitions, so that its reference links are
    // links. Footnotes it does not use are left out. *addedLine is the first
    // line of what was added (-1: nothing was), for the constructor. The
    // selection alone when nothing is needed, or when it leaves a block open
    // (a code block) that what follows would become part of.
    static QString selectionText(const QString &document, int from, int to, int *addedLine);

    // `html` with the address of each link after its text, in brackets: not
    // for a link to a place in the document, nor for one whose text is its
    // address (an autolink).
    // The text added, in order, goes to *added (as it shows: " (address)").
    static QString withLinkAddresses(const QString &html, QStringList *added = nullptr);

    // The document's figures and tables, in its order (after paginate();
    // their pages once laid out).
    struct Item
    {
        enum class Kind { Picture, Diagram, Table };
        Kind kind = Kind::Picture;
        // "figure-2-1a2b3c4d": the kind, its place among the figures (or
        // tables) from 1, and the start of a SHA-1: of a picture's address
        // and which of the pictures with that address it is (so that its
        // description, which a caption written to the document changes, is
        // not part of it), else of the block's source. The same for the same
        // text in any session; choices whose id is not found are matched by
        // a picture's id as it was made before (from its block's source, as
        // print settings files may have it), else by kind and hash alone if
        // one item has them.
        QString id;
        int number = 0; // Figure (Table) number; 0: not numbered
        // The picture's file name, the diagram's title (else "Diagram"),
        // the table's first header cell (else "Table").
        QString name;
        QString caption;         // As printed, after its label; empty: none
        QString documentCaption; // From the document: a picture's description, a diagram's title
        bool themed = false;     // A diagram whose colours follow a theme (Mermaid's, not Graphviz's)
        int page = -1;           // From 0; -1: not laid out yet
        // On its page, in points from the content area's top-left (a table
        // in the margins reaches outside it; on a sideways page, of that
        // page's content area).
        QRectF rect;
        bool moved = false;   // Away from its place in the text
        bool sideways = false; // On a sideways page of its own
        // How it is laid out, for a list: "wrap · 25%", "centred · full",
        // "8.7 pt · margins", "own sideways page", ...
        QString summary;
        // How it is laid out (once rendered), for showing an item's choices:
        // the side the text is on (None: not wrapped; WrapRight: the figure
        // on the right) and where it sits (Left, Centre or Right; a table
        // Left or Centre), and what Automatic would give for each with its
        // other choices as they are; a figure's width, in per cent of the
        // column.
        TextAround around = TextAround::None;
        TextAround automaticAround = TextAround::None;
        ItemAlign align = ItemAlign::Left;
        ItemAlign automaticAlign = ItemAlign::Left;
        int widthPercent = 0;
        int firstLine = 0; // Source lines (0-based)
        int lastLine = 0;
        // Pictures that stand together: its group (in groups(); -1: none),
        // which picture of its paragraph it is (from 0: those after the
        // first are items only in a group), and, side by side with the
        // others, its place in the order they print and its row (from 0;
        // -1: it is not), and its letter ("a"; empty: none).
        int group = -1;
        int part = 0;
        int placeInGroup = -1;
        int groupRow = -1;
        QString letter;
    };
    const QList<Item> &items() const { return m_items; }
    // The document's groups of pictures that stand together, in its order. A
    // line of badges is none (all of its pictures lower than two lines).
    struct Group
    {
        // "group-1-1a2b3c4d": its place among the groups from 1, and a hash
        // of its pictures' ids. A group whose id has no choices takes those
        // of the one that had most of its pictures (ItemChoices::members).
        QString id;
        QList<int> pictures; // Its items, in the document's order
        bool sideBySide = false; // Laid out in rows, as one figure; else each as if alone
        QList<int> shown;    // Side by side: its pictures in the order they print...
        int number = 0;      // ... its number as a figure (0: none)...
        QString caption;     // ... and its own caption.
        int page = -1;       // From 0, of its first row (or picture); -1: not laid out yet
        int mostPerRow = 0;
        int widthPercent = 100; // Of the column
        qreal width = 0;        // In points
        ItemAlign align = ItemAlign::Left;
        QString summary;
        // Where its rows are: on each page it is on, in points as Item::rect
        // (with its text). `origin`: where its top left is, or would be.
        struct Part
        {
            int page = 0;
            QRectF rect;
            QPointF origin;
        };
        QList<Part> parts;
    };
    const QList<Group> &groups() const { return m_groups; }
    ItemChoices groupChoicesFor(int group, QString *foundId = nullptr) const;
    // Between each two pictures side by side in a row of a group on `page`:
    // their items and the space, as high as they are.
    struct Gap
    {
        int left = 0;
        int right = 0;
        QRectF rect;
    };
    QList<Gap> gapsOn(int page) const;
    // Where the pictures of a group side by side (Group::pictures; null: not
    // in it) would be on `page` with `options`, quickly, without laying out
    // anything: the text under them is taken as high as it is.
    QList<QRectF> groupSketch(int group, int page, const Options &options);
    // An item's (or a group's) id without its place: its kind and hash
    // ("figure-1a2b3c4d"), the same wherever it is in the document.
    static QString idKey(const QString &id);
    // The picture an item shows (a picture's, a diagram's), at the size it
    // is drawn; null for a table, or before it is rendered.
    // (A picture side by side with others: `width` points wide, else as drawn.)
    QImage itemPicture(int item, qreal width = 0) const;
    // The items of `text` (not laid out) as a selection of it needs them
    // (Options::documentItems).
    static QList<DocumentItem> documentItems(const QString &text, const Options &options);
    // A picture's description (alt text) in Markdown `text`: of the first
    // picture starting in characters from..to (to -1: the end) as the parser
    // reads the whole text (not one in code, in an HTML comment or in an
    // attribute), where it is and what it becomes for `description`, so that
    // the picture is described as that (escaped as Markdown, or as HTML for
    // an <img> tag; a reference to a link definition by its description
    // keeps its reference). The rest of the text is kept as it is. Nullopt
    // if no picture starts there. `nth`: the one after so many others there.
    struct Replacement
    {
        int from = 0;
        int to = 0;
        QString text;
        // The picture's address as the renderer takes it (a reference's from
        // its definition), to tell that it is still the same picture.
        QString address;
    };
    static std::optional<Replacement> describePicture(const QString &text, const QString &description, int from = 0,
                                                      int to = -1, int nth = 0);
    // The choices applying to an item (its own, else the defaults), with
    // its id; the id they were found under goes to *foundId (empty: none).
    ItemChoices choicesFor(int item, QString *foundId = nullptr) const;
    // A page of its own turned sideways (a wide table or equation): its
    // content area's size, in points (and PageSource::sidewaysMargins).
    bool isSideways(int index) const;
    QSizeF sidewaysSize() const { return m_sidewaysSize; }
    std::optional<QMarginsF> sidewaysMargins(int index) const override;
    // A page with a diagram on it (pageWaits).
    bool pageMayWait(int index) const override;
    // Its diagrams' blocks, made and ready, held (not let go to keep within
    // the limits) until releaseKeptPages: at most half the limit on pictures
    // (keptPageLimitBytes) for all pages kept.
    bool keepPage(int index) const override;
    void releaseKeptPages() const override;
    qsizetype keptPageBytes() const { return m_keptPageBytes; } // (Their pictures' bytes.)
    // For tests: the room for keepPage (-1: the default, half the limit on
    // pictures; 0: none, every page that may wait drawn ahead).
    static void setKeptPageLimitKiB(int kib);
    // How far pages may be drawn into the side margins (tables), in points.
    QMarginsF overhang() const override { return m_overhang; }
    // For tests: the paragraphs that say where a figure went (row's first
    // line, the text added).
    QList<std::pair<int, QString>> mentions() const;

    // For tests: what a page shows, block by block (blank lines left out).
    struct Placed
    {
        int column = 0;
        int firstLine = 0; // Source lines of the block (0-based)
        int lastLine = 0;
        md::RowKind kind = md::RowKind::Normal;
        bool whole = true;         // All of the block, not a part of it
        bool repeatHeader = false; // A table's part under its header again
        qreal top = 0;             // In points, from the top of the column
        qreal height = 0;
        // In points from the column's left: where the block is drawn (a
        // figure: where the picture is) and how wide.
        qreal left = 0;
        qreal width = 0;
        bool bottom = false;   // At the foot of the column (Place::Bottom)
        bool footnote = false; // A footnote at the foot (firstLine: its definition's)
        // A footnote: its number (from 0, in the order of first references),
        // where this part of it starts in it (in points), and whether it
        // reaches its end.
        int note = -1;
        qreal noteFrom = 0;
        bool noteEnds = false;
        bool beside = false;   // Text beside a figure (the figure is the Placed before)
        qreal scale = 1;       // Drawn this much smaller (or larger) than rendered
        int item = -1;         // Its index in items()
        int group = -1;        // Pictures side by side: their index in groups()
    };
    QList<Placed> pageContents(int index) const;
    // Of a column, in points.
    qreal columnWidth() const { return m_columnWidth; }
    // For tests: blocks rendered so far.
    int renderCount() const { return m_renderCount; }
    // For tests: parts of rows on the pages put in document order so far
    // (sorted or merged).
    qsizetype spotSteps() const { return m_spotSteps; }
    // For tests: bytes of decoded pictures the rendered blocks hold now.
    qsizetype pictureBytes() const;
    // The most bytes of decoded pictures the rendered blocks keep between
    // paints (for tests; -1: the default, pictureLimit).
    static constexpr qsizetype pictureLimit = qsizetype(128) * 1024 * 1024;
    static void setPictureLimitKiB(int kib);
    // The most bytes of downloaded pictures, as downloaded, kept for reading
    // them again (RenderContext::keptDownloads): those let go are decoded
    // again from these, as files are read again, even once the downloads'
    // cache has lost them. Pictures past this are kept decoded (and counted).
    static constexpr qsizetype downloadLimit = qsizetype(64) * 1024 * 1024;
    // The most rendered blocks kept (each holds a laid-out text document,
    // some 40 KiB; figures, captions, notes and text beside figures count
    // too): those used longest ago are let go once laid out, and made again
    // when painted (setBlockLimit is for tests; -1: the default). Some 80
    // MiB: a document of up to that many blocks prints without making any
    // again. (Blocks waiting for a picture or diagram, or showing a
    // download, are kept: made again, they could come out otherwise.)
    static constexpr int blockLimit = 2000;
    static void setBlockLimit(int blocks);
    // For tests: the most pages of text the layout makes before it stops,
    // complete (-1: as many as the document can fill; see paginateMore).
    static void setPageBudget(int pages);
    // The layout stopped at that budget, before the end of the text (the
    // pages after it are missing). Never so but for a fault in the layout.
    bool isCutShort() const { return m_cutShort; }
    // For tests: rendered blocks held now (captions, notes and text beside
    // figures too), and blocks made again since they were let go.
    int blocksKept() const;
    int remadeCount() const { return m_remadeCount; }
    // For tests: the text of each block on the pages, in order.
    QStringList renderedTexts() const;

private:
    struct Kept;
    struct Row;
    class Rows;
    struct Page;
    struct Note;
    struct Piece;

    static RenderContext context(const Options &options, qreal width, int height, qreal *scale);
    // Room at the right of a column for an equation's number, in units.
    qreal equationRoom() const;
    // The rows of the blocks and blank lines, not rendered yet.
    void parse();
    QString sourceOf(const Row &row) const;
    QString sourceOfLines(int first, int last) const;
    // How high a gap row is: the space between blocks if it carries it, else 0.
    int spaceOf(const Row &row) const;
    // Renders the row if it was not, or is out of date.
    Row &rendered(int row);
    void render(Row &row, const RenderContext &context);
    // The parts of render() for figures, tables and the text beside a figure.
    void renderFigure(Row &row, RenderContext ctx, const core::Block &block);
    void renderTable(Row &row, RenderContext ctx, const core::Block &block);
    void renderGroup(Row &row, const RenderContext &ctx);
    void wrapText(int index, const RenderContext &ctx, qreal textWidth, qreal x, int boxHeight);
    std::shared_ptr<RenderedBlock> renderCaption(const QString &html, const RenderContext &ctx, qreal width) const;
    // Its HTML as printed (the addresses added after links to *added).
    core::Block preparedBlock(const Row &row, QStringList *added) const;
    // A row's (a note's) block, made again in the context it was rendered in
    // if it was let go (with a figure's caption and the text beside it);
    // null if it has none. The blocks used longest ago are let go to keep at
    // most blockLimit (list, unlist, letGo and trimBlocks; keys: rows by
    // index, notes by -1 - index). Not those that could come out otherwise
    // if made again (remakeable()): waiting for a picture or diagram, or
    // showing a download.
    std::shared_ptr<const RenderedBlock> block(const Row &row) const;
    std::shared_ptr<const RenderedBlock> noteBlock(int note) const;
    bool remakeable(const RenderedBlock &block) const;
    // Calls `f` with each block that waits for a diagram or picture.
    void forEachWaitingBlock(const std::function<void(const RenderedBlock &)> &f) const;
    const Kept &kept(int key) const;
    template<typename F>
    void forEachBlock(int key, F &&f) const;
    bool canLetGo(int key) const;
    int blocksOf(int key) const;
    void list(int key) const;
    void unlist(int key) const;
    void letGo(int key) const;
    void trimBlocks() const;
    void findRefs(Row &row);
    Note &note(int index);
    int noteRule() const; // The room for the rule over footnotes
    void numberItems();
    void tellCells(const Row &row);
    // Groups: those of the blocks that are none for their pictures' sizes
    // left out; the choices of each (m_groupChoices); which of their
    // pictures print side by side, in order; and their rows made one.
    struct GroupLayout;
    std::vector<figures::PictureGroup> groupsIn(std::span<const core::Block> blocks);
    void matchGroupChoices();
    QList<int> shownIn(int group) const;
    bool isSideBySide(int group) const;
    void planGroups();
    bool planChanged() const;
    void joinGroupRows();
    GroupLayout layOutGroup(int group, const RenderContext &ctx, bool sketch) const;
    void placeGroup(const Row &row, int page, int yFrom, int yTo, qreal y, qreal columnLeft);
    // Renders the row again when the layout reaches it (and the figure it
    // is beside, which renders it).
    void markStale(int row);
    void finish();
    // The pages of rows placed on pages of their own, after the page their
    // place is on.
    void addDetachedPages(int until);
    void paintRow(QPainter &painter, const Row &row, qreal top, qreal width, int scaledTo = 0) const;
    // The decoded pictures of the rows' and notes' blocks (captions and text
    // beside figures too; diagrams' drawings): one just rendered or painted
    // is the last to let its pictures go; trimPictures() lets those of the
    // ones used longest ago go (read again when painted) until no more than
    // the limit is held. What cannot be read again (a diagram's drawing, a
    // download) goes with its blocks, which are made again when painted;
    // where they cannot be, it counts as held all the same.
    qsizetype heldBytesOf(int key) const;
    void touchPictures(int key) const;
    void touchPictures(const Row &row) const;
    void trimPictures() const;
    void paintColumn(QPainter &painter, const md::Column &column, qreal width) const;
    // After a page is filled: the items that moved away from it, and the
    // paragraphs before them, which say so; true if one was changed.
    bool mentionMoves(const md::Screen &screen);
    void placeItems(int page);

    QString m_text;
    Options m_options;
    int m_addedLine = -1;
    QString m_title;
    std::vector<int> m_lineStarts;
    std::vector<Row> m_rows;
    FigureIndex m_figures; // Of the blocks parsed (Row::blockIndex)
    std::vector<int> m_lineToRow;
    bool m_parsed = false;
    std::unique_ptr<Rows> m_source;
    std::vector<Page> m_pages;
    // Every part of a row on the pages, in document order: for pageAt.
    struct Spot
    {
        int row = 0;
        int y = 0;
        int page = 0;
    };
    std::vector<Spot> m_spots;
    qsizetype m_spotSteps = 0;
    // Puts the spots from `from` on (a page's) in document order among the others.
    void orderSpots(size_t from);
    QList<Item> m_items;
    std::vector<int> m_itemRows; // Row of each item
    QList<Group> m_groups;
    std::vector<QList<QByteArray>> m_groupTags; // The <img> tag of each of their pictures
    QList<qsizetype> m_groupChoices;            // In Options::items; -1: none
    bool m_groupsWait = false; // A picture of one, or of what may be one, is not in yet
    QStringList m_earlierIds;    // Of each item (DocumentItem::earlierId)
    // How many items have each kind and hash (of the whole document's, when
    // printing a selection), earlier ids' too.
    QHash<QString, int> m_itemKeys;
    // Options::items by id (the first with it), and by kind and hash (the
    // first with them, and how many have them): see indexChoices.
    QHash<QString, qsizetype> m_choicesById;
    QHash<QString, std::pair<qsizetype, int>> m_choicesByKey;
    void indexChoices();
    std::vector<Note> m_notes;   // Footnotes at the foot of columns, by first reference
    QHash<QString, int> m_noteIndex; // By name (fn-NAME)
    QHash<QString, int> m_linkNumbers; // Address -> footnote number (Options::linkFootnotes)
    int m_detachedFrom = 0; // The next row whose own pages are still to add
    QSizeF m_sidewaysSize;
    QMarginsF m_sidewaysMargins;
    QMarginsF m_overhang;
    // The space between two blocks (spacing::betweenBlocks), in units: what
    // a gap row that carries it is high (see Row::spacing).
    int m_gapHeight = 0;

    // Layout: units of the rendering (about a 96th of an inch, so that the
    // renderer's pixel sizes look as on screen) per point.
    qreal m_scale = 1;
    QSizeF m_size;
    qreal m_columnWidth = 0;
    std::shared_ptr<KeptDownloads> m_downloads; // Of the rows' web pictures
    mutable QList<int> *m_recording = nullptr; // paintedKeys
    mutable QSet<int> m_pinned;                // The page pageWaits checks: not let go
    mutable QSet<int> m_keptPages;             // Diagrams' blocks kept for a printer job (keepPage)
    mutable qsizetype m_keptPageBytes = 0;
    std::unique_ptr<RenderContext> m_context; // The rows are rendered in
    std::shared_ptr<const RenderContext> m_madeContext; // The same, for Row::madeIn
    Options m_laidOut;     // The options the rows were rendered for
    qreal m_renderedWidth = -1;
    int m_columnHeight = 0;
    // The layout in progress: where the next page starts.
    std::unique_ptr<md::ReadFlow> m_flow;
    md::Position m_next;
    // The places pages started at since the text last moved on (a page
    // that only places a figure that moved on, or a footnote carried over).
    std::vector<md::Position> m_stalled;
    // The pages of text so far, and what they can hold at most: the rows up
    // to m_budgetRow (not included) and their height in units.
    int m_flowPages = 0;
    int m_budgetRow = 0;
    qint64 m_budgetUnits = 0;
    int pageBudget();
    bool m_cutShort = false;
    // The footnotes some of which is on the pages so far (md::RowSource::
    // footnotePlaced): each is placed once, whatever order the layout takes.
    std::vector<bool> m_notesPlaced;
    void markNotePlaced(int note);
    void markNotesPlaced(const std::vector<md::Segment> &notes);
    bool m_complete = false;
    bool m_arrived = false;
    int m_renderCount = 0;
    mutable std::list<int> m_blocks; // Rows and notes whose blocks may be let go, used longest ago first
    mutable int m_blockCount = 0;    // The blocks they hold
    mutable int m_remadeCount = 0;
    mutable std::list<int> m_holding; // Rows whose blocks hold pictures, used longest ago first
    mutable qsizetype m_heldBytes = 0; // As each was when last used
};

} // namespace vn::print
