// Find and replace over a QTextDocument, following VS Code's find widget
// semantics (match case, whole word, regex, preserve case).
#pragma once

#include <QList>
#include <QRegularExpression>
#include <QString>

#include <atomic>
#include <limits>

class QTextDocument;

namespace vn::search {

struct Options
{
    QString pattern;
    bool caseSensitive = false;
    bool wholeWord = false;
    bool regex = false;
};

// A match as document positions [start, end). Plain ints, not QTextCursors:
// Qt adjusts every live cursor on each edit, so thousands of them make every
// keystroke and every replacement slow.
struct Range
{
    int start = 0;
    int end = 0;
    bool operator==(const Range &other) const = default;
};

// Options with the regular expression compiled once, to share between
// validation, searching and replacing.
class Compiled
{
public:
    explicit Compiled(const Options &options);
    const Options &options() const { return m_options; }
    bool isValid() const { return m_valid; }
    const QRegularExpression &regex() const { return m_regex; }

private:
    Options m_options;
    QRegularExpression m_regex;
    bool m_valid = true;
};

// Most matches collected unless a search asks for another limit; VS Code
// stops counting and highlighting at the same number.
constexpr int maxMatches = 19999;
// For a search that must find every match (Replace All does not stop at
// maxMatches either, as in VS Code).
constexpr int noLimit = std::numeric_limits<int>::max();

// False if the regex does not compile.
bool isValid(const Options &options);

// Non-empty matches in document order, at most `limit`, optionally limited
// to [scopeStart, scopeEnd). Matches never span lines.
QList<Range> findAll(QTextDocument *document, const Compiled &query, int scopeStart = -1, int scopeEnd = -1,
                     int limit = maxMatches);
QList<Range> findAll(QTextDocument *document, const Options &options, int scopeStart = -1, int scopeEnd = -1,
                     int limit = maxMatches);

// The same search over QTextDocument::toRawText(), for a worker thread: it
// touches no document. Returns the same ranges as findAll() would on the
// document the text came from. Gives up and returns nothing once `cancel` is
// set (checked between lines; a regex call already running cannot be stopped).
QList<Range> findAllInText(QString rawText, const Compiled &query, int scopeStart = -1, int scopeEnd = -1,
                           const std::atomic<bool> *cancel = nullptr, int limit = maxMatches);

// Brings `matches` (the result of findAll() with `query` and `limit` before an
// edit, whole document) up to date after QTextDocument::contentsChange(pos,
// removed, added): matches on the lines the edit touched are searched again,
// the ones after it move by the change in length. Returns false and leaves
// `matches` alone when that is not clearly safe (a pattern that could mean
// more than one line, a result cut off at `limit`, a very large edit): the
// caller then searches the whole document. Otherwise the result equals
// findAll()'s on the edited document.
bool patchMatches(QTextDocument *document, const Compiled &query, QList<Range> &matches, int pos, int removed,
                  int added, int limit = maxMatches);

// The line a replacement last read, so consecutive matches on one line do not
// copy it again.
struct LineText
{
    int blockPosition = -1;
    QString text;
};

// The text that replaces a match. In regex mode $0-$9 and $& insert groups,
// and \n, \t and \\ are escapes. With preserveCase the replacement copies the
// match's casing (UPPER, lower or Capitalized).
QString replacementFor(QTextDocument *document, const Compiled &query, Range match, const QString &replacement,
                       bool preserveCase, LineText *line = nullptr);
QString replacementFor(QTextDocument *document, const Options &options, Range match, const QString &replacement,
                       bool preserveCase);

} // namespace vn::search
