// \tag in display math, which MicroTeX does not know: the TeX is split into
// what MicroTeX draws and the tag, which the block draws itself at the
// column's right edge (see BlockRenderer's taggedFormula).
#pragma once

#include <QString>
#include <QStringList>

namespace vn::mathtag {

struct Split
{
    QString body; // The TeX without \tag, \tag*, \notag and \nonumber.
    bool hasTag = false;
    QString tag; // The first tag's argument, as written.
    bool starred = false; // \tag*: shown without parentheses.
};

// Takes out every \tag{..}, \tag*{..}, \notag and \nonumber; the first tag is
// the result's. Braces in the argument must balance (\{ and \} do not count);
// a % comment is left alone, as are longer commands (\tagged, \nonumbers).
inline Split split(const QString &tex)
{
    Split result;
    const qsizetype size = tex.size();
    qsizetype keep = 0; // Start of the text not yet copied.
    auto isLetter = [](QChar c) { return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z'); };
    for (qsizetype i = 0; i < size;) {
        const QChar c = tex.at(i);
        if (c == u'%') {
            while (i < size && tex.at(i) != u'\n')
                ++i;
            continue;
        }
        if (c != u'\\') {
            ++i;
            continue;
        }
        qsizetype end = i + 1;
        if (end < size && isLetter(tex.at(end))) {
            while (end < size && isLetter(tex.at(end)))
                ++end;
        } else {
            i = qMin(size, end + 1); // \\, \{, \%, \$ ...: one character.
            continue;
        }
        const QStringView name = QStringView(tex).mid(i + 1, end - i - 1);
        if (name == u"notag" || name == u"nonumber") {
            result.body += QStringView(tex).mid(keep, i - keep);
            keep = i = end;
            continue;
        }
        if (name != u"tag") {
            i = end;
            continue;
        }
        qsizetype at = end;
        const bool star = at < size && tex.at(at) == u'*';
        if (star)
            ++at;
        qsizetype open = at;
        while (open < size && tex.at(open).isSpace())
            ++open;
        qsizetype close = -1;
        if (open < size && tex.at(open) == u'{') {
            int depth = 0;
            for (qsizetype j = open; j < size; ++j) {
                const QChar d = tex.at(j);
                if (d == u'\\') {
                    ++j; // \{ and \}.
                } else if (d == u'{') {
                    ++depth;
                } else if (d == u'}' && --depth == 0) {
                    close = j;
                    break;
                }
            }
        }
        result.body += QStringView(tex).mid(keep, i - keep);
        if (close < 0) {
            // No argument (or never closed): the command goes, the rest stays.
            keep = i = at;
            continue;
        }
        if (!result.hasTag) {
            result.hasTag = true;
            result.starred = star;
            result.tag = tex.mid(open + 1, close - open - 1);
        }
        keep = i = close + 1;
    }
    result.body += QStringView(tex).mid(keep);
    return result;
}

// The TeX of the tag's label: "(text)" in text, whose $..$ parts are math,
// so that it is typeset in the equation's own fonts. Empty when there is
// nothing to show.
inline QString label(const Split &s)
{
    if (!s.hasTag)
        return {};
    const QString shown = s.starred ? s.tag : u'(' + s.tag + u')';
    if (shown.trimmed().isEmpty())
        return {};
    QString out;
    QString text;
    auto flush = [&] {
        if (!text.isEmpty())
            out += QStringLiteral("\\text{") + text + u'}';
        text.clear();
    };
    bool math = false;
    QString part;
    // Split on unescaped $; an unmatched last $ is a dollar sign.
    QStringList pieces;
    for (qsizetype i = 0; i < shown.size(); ++i) {
        const QChar c = shown.at(i);
        if (c == u'\\' && i + 1 < shown.size()) {
            part += c;
            part += shown.at(++i);
        } else if (c == u'$') {
            pieces.append(part);
            part.clear();
        } else {
            part += c;
        }
    }
    const bool closed = pieces.size() % 2 == 0;
    if (!closed) {
        // Odd number of $: the last one opened nothing.
        part = pieces.takeLast() + QStringLiteral("\\$") + part;
    }
    pieces.append(part);
    for (const QString &piece : std::as_const(pieces)) {
        if (math) {
            flush();
            out += piece;
        } else {
            text = piece;
            flush();
        }
        math = !math;
    }
    return out;
}

} // namespace vn::mathtag
