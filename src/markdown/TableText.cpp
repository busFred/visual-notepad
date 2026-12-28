#include "TableText.h"

#include <QMimeData>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextTable>

namespace vn {

namespace {

// The HTML of a stretch of a cell in one format.
QString formattedHtml(const QString &text, const QTextCharFormat &format, bool header)
{
    QString html = text.toHtmlEscaped();
    html.replace(u'\n', QLatin1String("<br>"));
    const auto wrap = [&html](bool on, const char *tag) {
        if (on)
            html = u'<' + QLatin1String(tag) + u'>' + html + QLatin1String("</") + QLatin1String(tag) + u'>';
    };
    wrap(format.fontFixedPitch(), "code");
    wrap(format.fontStrikeOut(), "s");
    wrap(format.fontItalic(), "i");
    wrap(!header && format.fontWeight() > QFont::Medium, "b");
    // (The view's own marks and task boxes are no links.)
    const QString href = format.isAnchor() ? format.anchorHref() : QString();
    if (!href.isEmpty() && !href.startsWith(QLatin1String("vn-")))
        html = QStringLiteral("<a href=\"%1\">").arg(href.toHtmlEscaped()) + html + QLatin1String("</a>");
    return html;
}

struct Piece
{
    QString text;
    QTextCharFormat format;
};

} // namespace

TableText TableText::read(const QTextTable &table,
                          const std::function<QString(const QTextCharFormat &)> &objectText)
{
    TableText result;
    result.rows = table.rows();
    result.cols = table.columns();
    std::vector<std::vector<Piece>> pieces;
    // The header row: Qt keeps no more of <th> than its bold.
    bool boldRow = true;
    for (int row = 0; row < result.rows; ++row) {
        for (int col = 0; col < result.cols; ++col) {
            const QTextTableCell from = table.cellAt(row, col);
            if (!from.isValid() || from.row() != row || from.column() != col)
                continue; // (Under a cell that spans it.)
            Cell cell;
            cell.row = row;
            cell.col = col;
            cell.rowSpan = from.rowSpan();
            cell.colSpan = from.columnSpan();
            std::vector<Piece> parts;
            const QTextBlock first = from.firstCursorPosition().block();
            cell.alignment = first.blockFormat().alignment() & Qt::AlignHorizontal_Mask;
            if (!first.blockFormat().hasProperty(QTextFormat::BlockAlignment))
                cell.alignment = {};
            for (QTextBlock block = first; block.isValid() && block.position() <= from.lastPosition(); block = block.next()) {
                if (block != first)
                    parts.push_back({QStringLiteral("\n"), QTextCharFormat()});
                for (auto it = block.begin(); !it.atEnd(); ++it) {
                    const QTextCharFormat format = it.fragment().charFormat();
                    QString text = it.fragment().text();
                    text.replace(QChar::LineSeparator, u'\n');
                    if (text.contains(QChar::ObjectReplacementCharacter))
                        text.replace(QChar::ObjectReplacementCharacter, objectText(format));
                    if (row == 0 && !text.trimmed().isEmpty() && format.fontWeight() <= QFont::Medium)
                        boldRow = false;
                    parts.push_back({text, format});
                }
            }
            for (const Piece &part : parts)
                cell.text += part.text;
            result.cells.push_back(std::move(cell));
            pieces.push_back(std::move(parts));
        }
    }
    for (size_t i = 0; i < result.cells.size(); ++i) {
        Cell &cell = result.cells[i];
        cell.header = cell.row == 0 && boldRow;
        for (const Piece &part : pieces[i])
            cell.html += formattedHtml(part.text, part.format, cell.header);
    }
    return result;
}

std::vector<QString> TableText::grid() const
{
    std::vector<QString> places(size_t(rows) * size_t(cols));
    for (const Cell &cell : cells)
        places[size_t(cell.row) * size_t(cols) + size_t(cell.col)] = cell.text;
    return places;
}

QString TableText::csv() const
{
    const std::vector<QString> places = grid();
    QString out;
    for (size_t i = 0; i < places.size(); ++i) {
        const QString &text = places[i];
        // (Spaces at the ends are a cell's own too: some readers drop them.)
        const bool quoted = text.contains(u',') || text.contains(u'"') || text.contains(u'\n') || text.contains(u'\r')
                            || text != text.trimmed();
        if (quoted)
            out += u'"' + QString(text).replace(u'"', QLatin1String("\"\"")) + u'"';
        else
            out += text;
        out += (i + 1) % size_t(cols) ? QStringLiteral(",") : QStringLiteral("\r\n");
    }
    return out;
}

QString TableText::plain() const
{
    const std::vector<QString> places = grid();
    QString out;
    for (size_t i = 0; i < places.size(); ++i) {
        QString text = places[i];
        text.replace(u'\n', u' ').replace(u'\t', u' ');
        out += text + ((i + 1) % size_t(cols) ? u'\t' : u'\n');
    }
    return out;
}

QString TableText::html(bool formatted) const
{
    QString out = QStringLiteral("<table>\n");
    int row = -1;
    for (const Cell &cell : cells) {
        for (; row < cell.row; ++row)
            out += row < 0 ? QStringLiteral("<tr>") : QStringLiteral("</tr>\n<tr>");
        const QLatin1String tag(cell.header ? "th" : "td");
        out += u'<' + tag;
        if (cell.colSpan > 1)
            out += QStringLiteral(" colspan=\"%1\"").arg(cell.colSpan);
        if (cell.rowSpan > 1)
            out += QStringLiteral(" rowspan=\"%1\"").arg(cell.rowSpan);
        if (cell.alignment & Qt::AlignHCenter)
            out += QLatin1String(" align=\"center\"");
        else if (cell.alignment & Qt::AlignRight)
            out += QLatin1String(" align=\"right\"");
        else if (cell.alignment & Qt::AlignLeft)
            out += QLatin1String(" align=\"left\"");
        QString content = formatted ? cell.html : formattedHtml(cell.text, QTextCharFormat(), true);
        // Excel starts a new row at a <br> that does not say otherwise.
        if (!formatted)
            content.replace(QLatin1String("<br>"), QLatin1String("<br style=\"mso-data-placement:same-cell\">"));
        out += u'>' + content + QLatin1String("</") + tag + u'>';
    }
    for (; row < rows - 1; ++row) // (Rows under cells that span them.)
        out += row < 0 ? QStringLiteral("<tr>") : QStringLiteral("</tr>\n<tr>");
    out += QLatin1String("</tr>\n</table>\n");
    return out;
}

// (Programs guess the encoding of HTML that does not name it.)
static QString htmlDocument(const QString &table)
{
    return QStringLiteral("<html><head><meta charset=\"utf-8\"></head><body>\n") + table + QStringLiteral("</body></html>\n");
}

QMimeData *TableText::csvData() const
{
    auto *mime = new QMimeData;
    const QString text = csv();
    mime->setData(QStringLiteral("text/csv"), text.toUtf8());
    // (Qt gives the text the line ends of the system.)
    mime->setText(QString(text).replace(QLatin1String("\r\n"), QLatin1String("\n")));
    mime->setHtml(htmlDocument(html(false)));
    return mime;
}

QMimeData *TableText::htmlData() const
{
    auto *mime = new QMimeData;
    mime->setHtml(htmlDocument(html(true)));
    mime->setText(plain());
    return mime;
}

} // namespace vn
