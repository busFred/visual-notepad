// The folder beside a document that keeps what the user set for reading and
// printing it: "notes.md.layout" beside notes.md, with "reading" and
// "printing" in it, each holding JSON files a person can read. Files only: no
// widgets, and no word of what is in them but "format" and "version".
//
// The folder may come from someone else, with the document. So nothing is
// read or written through a link (the folder, the two in it, the files), a
// file is read only if it is an ordinary one of a sane size, and whatever is
// not understood is left alone: writing gives a new file another name rather
// than replace it. Every function may be called on any thread.
#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace vn::layouts {

enum class Part { Reading, Printing };

// "<dir>/<file name>.layout"; empty for a document without a path.
QString folderFor(const QString &documentPath);
// The part's own folder in it (whether or not it exists).
QString partPath(const QString &folder, Part part);

// A file in a part, by its name there (never a path).
struct Entry
{
    QString name;
    QDateTime modified;
    qint64 size = 0;
    bool operator==(const Entry &) const = default;
};
// The part's ".json" files that may be read: ordinary files, not links, not
// larger than mostBytes; by name. At most mostFiles of them (the newest).
QList<Entry> entries(const QString &folder, Part part);
inline constexpr qint64 mostBytes = 4 * 1024 * 1024;
inline constexpr qsizetype mostFiles = 1000;

// The object in the file, if it can be read and its "format" is `format`.
std::optional<QJsonObject> read(const QString &folder, Part part, const QString &name, const QString &format);

// Whether anything has this name in the part: a file, a folder or a link.
bool isTaken(const QString &folder, Part part, const QString &name);
// Whether it is sure that nothing has it: not when a folder on the way may
// not be looked into, or the document's own is away (a drive taken out).
bool isGone(const QString &folder, Part part, const QString &name);

// Writes the file whole or not at all, making the folders if need be. False,
// and why in *error, if it cannot be; a link is never written through.
bool write(const QString &folder, Part part, const QString &name, const QJsonObject &json, QString *error = nullptr);
// As write(), under a name no file has yet: `name` (made safe) or
// "name (2)", ... Returns the file's name; empty if it could not be written.
QString writeNew(const QString &folder, Part part, const QString &name, const QJsonObject &json, QString *error = nullptr);
// Gives the file another name: as writeNew() finds one. Returns the name it
// has then: the old one if it could not be renamed.
QString rename(const QString &folder, Part part, const QString &from, const QString &to);
// Takes the file away, and the folders if nothing is left in them.
bool remove(const QString &folder, Part part, const QString &name, QString *error = nullptr);

// `name` as a file name every system takes (without ".json"): what Windows,
// macOS or Linux refuse becomes "_", and it is not too long. Never empty.
QString safeFileName(const QString &name);

// A name the user gives a layout or a print: on one line, not too long.
QString cleanName(const QString &name);
inline constexpr qsizetype mostNameLength = 80;

// Times as the files have them: UTC, as ISO 8601.
QString timeText(const QDateTime &time);
QDateTime timeFrom(const QJsonValue &value);

} // namespace vn::layouts
