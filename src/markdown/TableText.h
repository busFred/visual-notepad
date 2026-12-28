// A rendered table as text to copy: its cells as they read on the page, and
// the forms other programs take (CSV for files, tab separated text, HTML for
// spreadsheets and word processors).
#pragma once

#include <QString>
#include <QTextFormat>

#include <functional>
#include <vector>

class QMimeData;
class QTextTable;

namespace vn {

struct TableText
{
    // A cell, at its top left place (it may span more).
    struct Cell
    {
        int row = 0;
        int col = 0;
        int rowSpan = 1;
        int colSpan = 1;
        bool header = false;
        Qt::Alignment alignment; // Horizontal; none: the default.
        QString text;            // As shown; '\n' between its lines.
        QString html;            // The same with its bold, links and so on.
    };
    int rows = 0;
    int cols = 0;
    std::vector<Cell> cells; // Row by row.

    // `objectText`: what a character that is no letter (a formula, a picture)
    // reads as.
    static TableText read(const QTextTable &table, const std::function<QString(const QTextCharFormat &)> &objectText);

    // By RFC 4180: lines end in CR LF; a cell with a comma, a quotation mark
    // or a line break is in quotation marks, a line break in it kept (as LF,
    // which spreadsheets write). A cell spanning others is followed by empty
    // ones. Nothing is changed in a cell, also not one that a spreadsheet
    // would take for a formula (=, +, -, @).
    QString csv() const;
    // Tab separated, a line a row; tabs and line breaks in cells are spaces.
    QString plain() const;
    // A <table> alone, without styles but for the alignment of cells.
    // `formatted`: with the cells' bold, italic, code and links.
    QString html(bool formatted) const;

    // For the clipboard. CSV: text/csv and the text are CSV, for files and
    // editors; beside them the table is there as HTML, which spreadsheets
    // take first and put in cells, whatever separator the system's language
    // has. (As text alone, a paste of commas ends in one column.)
    QMimeData *csvData() const;
    QMimeData *htmlData() const;

private:
    // The text of every place of the grid, row by row.
    std::vector<QString> grid() const;
};

} // namespace vn
