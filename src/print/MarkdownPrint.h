// Printing a Markdown file as the Visual view shows it: each block rendered
// by RenderedBlock for the width of a column, on white paper in the default
// theme's colours, and laid out in pages of one or two columns by read mode's
// rules (md::ReadFlow): a heading does not end a column, a table breaks
// between its rows and repeats its header, a picture moves whole to the next
// column, blank space is dropped at the top of a column.
#pragma once

#include "markdown/ReadFlow.h"
#include "print/PrintLayout.h"
#include "print/PrintSettings.h"

#include <QList>
#include <QString>
#include <QUrl>

#include <memory>
#include <vector>

namespace vn {
class RenderedBlock;
struct RenderContext;
}

namespace vn::print {

class MarkdownSource : public PageSource
{
public:
    struct Options
    {
        int columns = 1;            // 1 or 2
        bool linkAddresses = false; // A link's address after its text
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
        bool remoteImages = false;
        bool operator==(const Options &) const = default;
    };
    // Between two columns, in points (a quarter of an inch).
    static constexpr qreal columnGap = 18;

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
    // same as if all were rendered again.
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
    };
    QList<Placed> pageContents(int index) const;
    // Of a column, in points.
    qreal columnWidth() const { return m_columnWidth; }
    // For tests: blocks rendered so far.
    int renderCount() const { return m_renderCount; }
    // For tests: the text of each block on the pages, in order.
    QStringList renderedTexts() const;

private:
    struct Row;
    class Rows;
    struct Page;

    static RenderContext context(const Options &options, qreal width, int height, qreal *scale);
    // Room at the right of a column for an equation's number, in units.
    qreal equationRoom() const;
    // The rows of the blocks and blank lines, not rendered yet.
    void parse();
    QString sourceOf(const Row &row) const;
    // Renders the row if it was not, or is out of date.
    Row &rendered(int row);
    void render(Row &row, const RenderContext &context);
    void finish();

    QString m_text;
    Options m_options;
    int m_addedLine = -1;
    QString m_title;
    std::vector<int> m_lineStarts;
    std::vector<Row> m_rows;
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

    // Layout: units of the rendering (about a 96th of an inch, so that the
    // renderer's pixel sizes look as on screen) per point.
    qreal m_scale = 1;
    QSizeF m_size;
    qreal m_columnWidth = 0;
    std::unique_ptr<RenderContext> m_context; // The rows are rendered in
    Options m_laidOut;     // The options the rows were rendered for
    qreal m_renderedWidth = -1;
    int m_columnHeight = 0;
    // The layout in progress: where the next page starts.
    std::unique_ptr<md::ReadFlow> m_flow;
    md::Position m_next;
    bool m_complete = false;
    bool m_arrived = false;
    int m_renderCount = 0;
};

} // namespace vn::print
