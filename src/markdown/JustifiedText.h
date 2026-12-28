// Justified paragraphs in a rendered block's document (see Justify.h).
#pragma once

#include "Justify.h"

#include <QString>

#include <vector>

class QTextDocument;

namespace vn {

// Sets the paragraphs, list items and quotes of a document laid out by Qt so
// that their lines reach the right edge, and hides that from everyone else.
//
// Qt lays the text out as it is first; the widths of its words are read off
// that layout (so a paragraph of one line is left alone and costs nothing).
// Each break breakLines() chose is then made in the document itself: a line
// separator in the place of the space, or after a hyphen put into a divided
// word. Qt breaks there whatever the widths, so no line depends on how it
// would have broken it. The letters' width and the spaces of each line are
// formats of the paragraph's QTextLayout, not of its text: the document's
// own formats stay as the HTML made them.
//
// The document's text then differs from the block's by those characters:
// positions go through toDocument(), endToDocument() and toText(), and the
// text through textOf().
class JustifiedText
{
public:
    // Lays `doc` out `width` wide, justified (or not: Mode::Off).
    // `codeFamily`: the font of inline code, which is not divided or
    // stretched, as addresses, formulas and pictures are not.
    void layOut(QTextDocument &doc, qreal width, justify::Mode mode, const QString &codeFamily);
    // Takes it all out again (`doc` lays itself out again when asked).
    void undo(QTextDocument &doc);

    // Where character `position` of the text is in the document: at a break,
    // the start of the line after it.
    int toDocument(int position) const { return position + added(position, true); }
    // The same for the end of a range: at a break, the end of the line
    // before it (without the hyphen).
    int endToDocument(int position) const { return position + added(position, false); }
    int toText(int position) const;
    // The document's plain text without the breaks.
    QString textOf(const QString &plain) const;

private:
    struct Break
    {
        int at = 0;     // In the text: the space it stands for, or where it is put in.
        int length = 0; // Characters put in; 0: it stands for the space `was`.
        int before = 0; // Characters put in by the breaks before it.
        QChar was;
    };
    int added(int position, bool past) const;

    std::vector<Break> m_breaks;   // Ascending.
    std::vector<int> m_paragraphs; // Those with breaks (block numbers).
};

} // namespace vn
