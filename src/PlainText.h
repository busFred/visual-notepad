#pragma once

#include <QString>

class QMessageBox;
class QWidget;

namespace vn {

// Text from documents and file names shown in widgets that guess rich text
// (tooltips, labels, message boxes). Guessed as HTML, an <img> in it would
// make Qt open the picture it names, on Windows even one on another machine
// (an SMB login that hands it the user's password hash), and links in it
// would be clickable. These keep such text plain.

// `text` cut to `maxLength` characters with an ellipsis in the middle.
QString elideMiddle(const QString &text, qsizetype maxLength);
// `text` with a place to wrap put into every run of `run` characters without
// one, for a label: an address without spaces would otherwise run out of
// the window, and what is past its edge is not seen. For showing only.
QString wrappable(const QString &text, qsizetype run = 40);
// Tooltip markup that shows `text` as written (spaces and line breaks kept),
// cut to `maxLength` characters with a trailing ellipsis.
QString plainToolTip(const QString &text, qsizetype maxLength = 512);
// Shows every label of `box` (text and informative text) as plain text
// without links. Call after setting the texts.
void makePlainText(QMessageBox &box);
// The text of an HTML fragment (entities decoded, tags dropped). Unlike a
// bare QTextDocumentFragment::fromHtml(), nothing the fragment names is
// loaded: Qt would otherwise open every background picture, style sheet and
// @import in it, a file on another machine included (see above), and read a
// file as large as /dev/zero whole.
QString plainTextOfHtml(const QString &html);
// QMessageBox::warning() with plain text.
void plainWarning(QWidget *parent, const QString &title, const QString &text);

} // namespace vn
