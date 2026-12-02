// Printing a Markdown file as the Visual view shows it: each block rendered
// by RenderedBlock for the width of a column, on white paper in the default
// theme's colours, and laid out in pages of one or two columns by read mode's
// rules (md::ReadFlow): a heading does not end a column, a table breaks
// between its rows and repeats its header, a picture moves whole to the next
// column, blank space is dropped at the top of a column.
#pragma once

#include "markdown/ReadFlow.h"
#include "print/PrintLayout.h"

#include <QList>
#include <QString>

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
        int textPercent = 100;      // Of the Visual view's text size
        QString baseDirectory;      // For pictures named by relative paths
        // The user agreed to this document's remote pictures: those already
        // downloaded print (nothing is downloaded for printing).
        bool remoteImages = false;
        bool operator==(const Options &) const = default;
    };
    // Between two columns, in points (a quarter of an inch).
    static constexpr qreal columnGap = 18;

    MarkdownSource(const QString &text, const Options &options);
    ~MarkdownSource() override;
    // Takes effect at the next paginate().
    void setOptions(const Options &options);
    const Options &options() const { return m_options; }

    void paginate(const QSizeF &size) override;
    int pageCount() const override;
    void paintPage(QPainter &painter, int index) const override;
    int pageAt(int position) const override;
    // The text of the first heading.
    QString documentTitle() const override { return m_title; }
    static QString titleOf(const QString &markdown);

    // Diagrams still being drawn (they print as their source until then).
    bool isPending() const { return m_pending; }
    // A diagram or picture came in: the blocks waiting for one are made
    // again at the next paginate().
    void picturesArrived();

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

private:
    struct Row;
    class Rows;
    struct Page;

    static RenderContext context(const Options &options, qreal width, int height, qreal *scale);
    void build(const RenderContext &context);
    void render(Row &row, const RenderContext &context);

    QString m_text;
    Options m_options;
    QString m_title;
    std::vector<int> m_lineStarts;
    std::vector<Row> m_rows;
    std::vector<int> m_lineToRow;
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
    Options m_laidOut;     // The options the rows were rendered for
    qreal m_renderedWidth = -1;
    int m_columnHeight = 0;
    bool m_pending = false;
    bool m_arrived = false;
    int m_renderCount = 0;
};

} // namespace vn::print
