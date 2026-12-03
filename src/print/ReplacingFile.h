#pragma once

#include <QFile>
#include <QString>

#include <memory>

class QIODevice;
class QTemporaryFile;

namespace vn::print {

// A file written whole beside `path` and then put in its place by one
// rename: a failure (a full disk) leaves what had the name as it was, and
// nothing is ever written where a link of that name leads (QSaveFile
// would): the rename replaces whatever has the name then, a link included,
// never the file it leads to. (A shortcut on Windows counts as a link too:
// QFileInfo::isSymLink is true for .lnk files.)
class ReplacingFile
{
public:
    explicit ReplacingFile(const QString &path);
    ~ReplacingFile(); // The file written beside is removed unless committed.

    // Looks at the name (false, and why in *error, if it is a link, or a
    // folder, a device or a file one may not write) and makes the file
    // beside it. Call it after any wait: what has the name is looked at now.
    bool open(QString *error = nullptr);
    // What to write to, once open.
    QIODevice *device() const;
    // Puts the file written in place, with the permissions of the one it
    // replaces (else those any new file gets, not owner-only ones). False,
    // and why in *error, if it could not be; a link put at the name since
    // open() is refused, and left as it is.
    bool commit(QString *error = nullptr);

    // For tests: puts the file in place as with Qt 6.10, which has no
    // QTemporaryFile::renameOverwrite.
    static void setOwnRenameForTests(bool own);

private:
    QString m_path;
    std::unique_ptr<QTemporaryFile> m_file;
    QFile::Permissions m_permissions;
};

} // namespace vn::print
