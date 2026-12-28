// A formula as MathML, for Word and other programs that take equations
// (core/src/mathml.rs writes it).
#pragma once

#include <QString>

class QMimeData;

namespace vn::mathml {

struct Result
{
    QString markup; // Empty: it cannot be written, `error` says why.
    QString error;
    bool tagLeftOut = false; // It has a \tag, which is not in the markup.
};

// `tex` without dollar signs; the user's macros are applied.
Result fromTex(const QString &tex, bool display);

// As W3C's MathML 3 (6.3) and Microsoft ("MathML Support in Microsoft 365")
// have it on the clipboard: under MathML's own names, and as text, which
// Word also reads as an equation.
QMimeData *clipboardData(const QString &markup);

} // namespace vn::mathml
