// Printing: pages laid out in points (1/72 inch), whatever the device, so the
// preview, a PDF and paper show the same lines on the same pages.
//
// A PageSource splits a document into pages of a given content size and
// paints one page; paintPage() here adds the header and footer around it.
// PlainTextSource prints any file as text. A Markdown source (printing the
// rendered document) implements the same interface.
#pragma once

#include <QDate>
#include <QFont>
#include <QList>
#include <QLocale>
#include <QPageLayout>
#include <QPageSize>
#include <QSizeF>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class QImage;
class QPagedPaintDevice;
class QPainter;
class QPrinter;

namespace vn::print {

enum class Header { None, FileName, FileNameAndDate, FilePath, Date, DocumentTitle };
enum class Footer { None, PageNumber, PageOfTotal, FileNameAndPage };
enum class Margins { Normal, Narrow, Wide };

// Settings values ("fileNameAndDate", …) and back; unknown ids give the default.
QString headerId(Header header);
Header headerFromId(const QString &id);
QString footerId(Footer footer);
Footer footerFromId(const QString &id);
QString marginsId(Margins margins);
Margins marginsFromId(const QString &id);

struct PageSetup
{
    QPageSize paper = QPageSize(QPageSize::A4);
    QPageLayout::Orientation orientation = QPageLayout::Portrait;
    Margins margins = Margins::Normal;
    Header header = Header::FileNameAndDate;
    Footer footer = Footer::PageOfTotal;
    qreal headerPoints = 8; // The header's and footer's text size

    // The paper as it lies (landscape is wider), in points.
    QSizeF paperSize() const;
    // Normal: 1 in all round; Narrow: 0.5 in; Wide: 1 in top and bottom, 2 in
    // left and right. The same whatever the orientation. Narrowed on paper
    // too small for them: together at most 3/4 of it across and down.
    QMarginsF margin() const;
    // Where the document goes: the paper less the margins. The header and
    // footer sit in the top and bottom margins.
    QRectF contentRect() const;
};

struct DocumentInfo
{
    QString name;  // File name; an untitled file's tab title
    QString path;  // Empty for an untitled file
    QString title; // The document's own title (Markdown), for Header::DocumentTitle
    QDate date;
};

struct HeaderText
{
    QString left;  // File name, path or title
    QString right; // Date
};
HeaderText headerText(Header header, const DocumentInfo &info);
// page counts from 1; a pageCount of 0 is not known yet ("Page 1 of …").
QString footerText(Footer footer, const DocumentInfo &info, int page, int pageCount);

// A document split into pages. Coordinates are points.
class PageSource
{
public:
    virtual ~PageSource() = default;
    // Splits the document into pages whose content area is `size`. Called
    // again whenever the paper, margins or the source's own options change.
    virtual void paginate(const QSizeF &size) = 0;
    // At least 1 once paginated (an empty document has one blank page).
    virtual int pageCount() const = 0;
    // Draws page `index` (from 0). The painter is in points with its origin
    // at the top-left of the content area; nothing may be drawn outside the
    // size given to paginate().
    virtual void paintPage(QPainter &painter, int index) const = 0;
    // The page (from 0) showing character `position` of the document, for
    // "Current page".
    virtual int pageAt(int position) const = 0;
    // The document's title, for Header::DocumentTitle; empty if it has none.
    virtual QString documentTitle() const { return {}; }
    // How far past the content area's left and right a page may draw (a
    // table grown into the side margins), in points.
    virtual QMarginsF overhang() const { return {}; }
    // A page of its own turned sideways (a wide table): it is laid out on
    // the paper turned a quarter, with these margins (in points, of the
    // turned paper); nullopt: as the others.
    virtual std::optional<QMarginsF> sidewaysMargins(int index) const
    {
        Q_UNUSED(index);
        return std::nullopt;
    }
    // Whether page `index` may have to wait before it can be painted as
    // laid out (a diagram drawn again: MarkdownSource::pageWaits). Pages
    // that never wait print straight to a printer, not drawn ahead (see
    // printPages).
    virtual bool pageMayWait(int index) const
    {
        Q_UNUSED(index);
        return false;
    }
    // For a printer job: keeps what page `index` (ready to paint) may wait
    // for, as it is, until releaseKeptPages(), so that it can be painted
    // straight in the job, waiting for nothing; false if there is no room
    // for it (then it is drawn ahead: see printPages).
    virtual bool keepPage(int index) const
    {
        Q_UNUSED(index);
        return false;
    }
    virtual void releaseKeptPages() const {}

    // Laying out a part at a time, so that a window can show the first pages
    // while the rest are laid out: beginPaginate() takes the size as
    // paginate() does but may leave the pages to paginateMore(), which lays
    // out more of them for about `milliseconds` (all that are left if
    // negative) and returns whether all are laid out. Until then
    // pageCount() is the pages laid out so far. paginate() does both at once.
    virtual void beginPaginate(const QSizeF &size) { paginate(size); }
    virtual bool paginateMore(int milliseconds)
    {
        Q_UNUSED(milliseconds);
        return true;
    }
    virtual bool isComplete() const { return true; }
    // Whether pageAt(position) is known yet (the pages laid out so far reach it).
    virtual bool hasPageAt(int position) const
    {
        Q_UNUSED(position);
        return isComplete();
    }
};

// Text in the editor's font, one source line after another; long lines
// wrap or are cut off at the margin. Line numbers are in a grey gutter, once
// per source line (not on the continuation of a wrapped line).
class PlainTextSource : public PageSource
{
public:
    struct Options
    {
        QFont font;               // Family (and stretch); the size is pointSize
        qreal pointSize = 10;
        int tabSize = 4;          // Tabs expand to the next multiple of this
        bool lineNumbers = true;
        bool wrap = true;
        int firstLineNumber = 1;  // Of the first line (printing a selection)
        bool operator==(const Options &) const = default;
    };

    PlainTextSource(const QString &text, const Options &options);
    // Takes effect at the next paginate().
    void setOptions(const Options &options) { m_options = options; }
    const Options &options() const { return m_options; }

    // Nothing is done when the size and options are those of the last time
    // (a new page range, header or footer).
    void paginate(const QSizeF &size) override;
    int pageCount() const override;
    void paintPage(QPainter &painter, int index) const override;
    // The page of the visual line holding the character (tabs as the
    // spaces they print as), not only of its source line.
    int pageAt(int position) const override;

    // For tests: the printed lines of a page (tabs expanded) and the number
    // shown beside each (0 on a continuation line).
    QStringList pageText(int index) const;
    QList<int> pageLineNumbers(int index) const;
    int linesPerPage() const { return m_linesPerPage; }
    // For tests: how many times the lines were laid out (wrapped) again.
    int layoutCount() const { return m_layoutCount; }
    // For tests: the characters the last layout measured or laid out, in
    // all and at most at once.
    qint64 measuredChars() const { return m_measured; }
    qsizetype longestMeasured() const { return m_longestMeasured; }
    // Where the text starts (after the gutter) and its width, in points.
    qreal textLeft() const;
    qreal textWidth() const;
    // The font as drawn: in twentieths of a point (see the .cpp).
    QFont layoutFont() const;

private:
    struct VisualLine
    {
        int line = 0;   // Index into m_lines
        int start = 0;  // Within the (expanded) line
        int length = 0;
        bool first = true;
    };

    QList<QString> m_raw;     // Source lines
    QList<QString> m_lines;   // The same, tabs expanded (by paginate)
    int m_expandedTabSize = 0;
    QList<int> m_lineStarts;  // Offset of each line in the original text
    QList<int> m_firstVisual; // Index of each line's first visual line
    QList<VisualLine> m_visual;
    Options m_options;
    Options m_laidOut; // The options of the last layout
    QSizeF m_size;
    int m_linesPerPage = 1;
    // In twips (1/20 pt): line height, gutter width, digit advance.
    qreal m_lineHeight = 0;
    qreal m_ascent = 0;
    qreal m_gutter = 0;
    qreal m_textWidthTw = 0;
    qreal m_charAdvance = 0; // If every ASCII character has this advance, else 0
    int m_layoutCount = 0;
    qint64 m_measured = 0;
    qsizetype m_longestMeasured = 0;
};

// Paints a whole page: the source's page in the content area, the header
// (left: name, right: date, a thin rule beneath) and the footer (centred).
// The painter is in points with its origin at the paper's top-left corner;
// the paper itself is not filled.
void paintPage(QPainter &painter, const PageSetup &setup, const DocumentInfo &info, const PageSource &source,
               int index);
// The paper of page `index` as it lies (turned for a sideways page), in points.
QSizeF pagePaper(const PageSetup &setup, const PageSource &source, int index);
// How renderPage draws a page of `paper` (points) asked for `width` pixels
// wide: the size of the image it gives, and how many times as large each
// way it draws it first, to average it down.
struct PageRaster
{
    QSize size;
    int over = 1;
};
PageRaster pageRaster(const QSizeF &paper, int width);
// The page on white paper, `width` pixels wide (see pageRaster).
QImage renderPage(const PageSetup &setup, const DocumentInfo &info, const PageSource &source, int index,
                  int width);
// Prints the pages (indices from 0, in the order given, repeats allowed)
// to a printer or a PDF writer. The device's paper and orientation must
// match setup; its margins are set to none. Returns false if the device
// could not start or take a new page, or printing stopped.
//
// `ready` (none: every page is ready): called with a page's index, it
// returns once that page can be painted as laid out (waiting meanwhile, as
// PrintDialog::waitToPaint does for MarkdownSource::pageWaits), or false to
// stop. To a printer, it is called only for the pages that may wait
// (PageSource::pageMayWait), each kept as it is (PageSource::keepPage) or
// drawn ahead into a file once ready, and the job begins only when all are,
// those drawn ahead printed from their files and the others painted straight, without any wait (a job once begun is finished by
// ending it); so the first page goes to the printer only after the last
// that may wait is ready, and stopped meanwhile, nothing is sent; nor is
// `source` touched after `ready` returned false (it may be gone with the
// wait): the pages kept until then (PageSource::keepPage) are the caller's
// to let go (releaseKeptPages), if it is still there. To a PDF
// writer (a file of our own, which the caller keeps only if all is
// written), it is called for each page, painted once ready.
bool printPages(QPagedPaintDevice &device, const PageSetup &setup, const DocumentInfo &info,
                const PageSource &source, const QList<int> &pages, const std::function<bool(int)> &ready = {});
bool printPages(QPrinter &printer, const PageSetup &setup, const DocumentInfo &info, const PageSource &source,
                const QList<int> &pages, const std::function<bool(int)> &ready = {});
// For tests: the bytes of files the last printer job drawn ahead used; and
// the folder pages are drawn ahead into (empty: a temporary one of their
// own, removed with them; else only the files are).
qint64 printStagedBytes();
void setPrintStagingDirectoryForTests(const QString &directory);
// For tests: the folder the last printer job drew pages ahead into (empty:
// it drew none ahead).
QString printLastStagingDirectory();
// The pages in the order to paint them: `pages` (ascending) last page first
// if asked, and `copies` times, each copy whole (collated) or each page
// `copies` times over.
QList<int> printOrder(const QList<int> &pages, bool lastPageFirst, int copies, bool collate);
// The pages (ascending) that CUPS options of the system print window pick:
// "page-set" (odd or even pages) and "page-ranges", by the document's page
// numbers; those options are taken out of *cupsOptions (key, value, ...).
// `parityFlipped`: Qt's window stored the other parity (it does when the
// range it was given starts on an even page).
QList<int> applyCupsPageChoices(const QList<int> &pages, QStringList *cupsOptions, bool parityFlipped);

// "1-3, 5" -> {0, 1, 2, 4} (indices from 0, sorted, no repeats). Also "7-"
// (to the end). On a mistake: an empty list and a message in *error.
QList<int> parsePageRanges(const QString &text, int pageCount, QString *error = nullptr);

// The paper of the default printer, else Letter where the locale's country
// uses it (CLDR's paperSize data) and A4 elsewhere.
QPageSize defaultPaper();
QPageSize paperForLocale(const QLocale &locale);

} // namespace vn::print
