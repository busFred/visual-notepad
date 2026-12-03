#include "print/ReplacingFile.h"

#include <QDir>
#include <QFileInfo>
#include <QObject>
#include <QTemporaryFile>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstdio>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vn::print {

namespace {

bool ownRename = QT_VERSION < QT_VERSION_CHECK(6, 11, 0);

bool fail(QString *error, const QString &reason)
{
    if (error)
        *error = reason;
    return false;
}

QString linkReason()
{
    return QObject::tr("It is a link to another file.");
}

// One rename that replaces what has the name `to` (a link itself, never
// the file it leads to): rename(2) on Unix; on Windows MoveFileExW, as Qt's
// own QFileSystemEngine::renameOverwriteFile.
bool renameOver(const QString &from, const QString &to, QString *error)
{
#ifdef Q_OS_WIN
    if (MoveFileExW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(from).utf16()),
                    reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(to).utf16()),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    return fail(error, qt_error_string(int(GetLastError())));
#else
    if (::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0)
        return true;
    return fail(error, qt_error_string(errno));
#endif
}

} // namespace

void ReplacingFile::setOwnRenameForTests(bool own)
{
    ownRename = own || QT_VERSION < QT_VERSION_CHECK(6, 11, 0);
}

ReplacingFile::ReplacingFile(const QString &path)
    : m_path(path)
{
}

ReplacingFile::~ReplacingFile() = default;

bool ReplacingFile::open(QString *error)
{
    const QFileInfo target(m_path);
    if (target.isSymLink())
        return fail(error, linkReason());
    // As QSaveFile: not over a folder, a device or a file one may not write.
    if (target.exists() && (!target.isFile() || !target.isWritable()))
        return fail(error, QObject::tr("It cannot be replaced."));
    m_file = std::make_unique<QTemporaryFile>(m_path + QStringLiteral(".XXXXXX"));
    if (!m_file->open()) {
        const QString reason = m_file->errorString();
        m_file.reset();
        return fail(error, reason);
    }
    // The permissions it replaces, or those of a new file (QTemporaryFile
    // makes its own for the owner only): a file made, never through a link,
    // and removed.
    m_permissions = target.exists() ? target.permissions() : QFile::Permissions();
    if (!m_permissions) {
        QFile probe(m_file->fileName() + u'~');
        if (probe.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            m_permissions = probe.permissions();
            probe.remove();
        }
    }
    return true;
}

QIODevice *ReplacingFile::device() const
{
    return m_file.get();
}

bool ReplacingFile::commit(QString *error)
{
    if (!m_file)
        return fail(error, {});
    if (!m_file->flush() || m_file->error() != QFileDevice::NoError)
        return fail(error, m_file->errorString());
#ifdef Q_OS_UNIX
    ::fsync(m_file->handle()); // (As QSaveFile: on the disk before it replaces the old one.)
#endif
    if (m_permissions)
        m_file->setPermissions(m_permissions);
    // A link put there meanwhile is someone's: left as it is.
    if (QFileInfo(m_path).isSymLink())
        return fail(error, linkReason());
#if QT_VERSION >= QT_VERSION_CHECK(6, 11, 0)
    if (!ownRename) {
        if (!m_file->renameOverwrite(m_path))
            return fail(error, m_file->errorString());
        m_file->setAutoRemove(false); // (It is the file now.)
        m_file.reset();
        return true;
    }
#endif
    // The name it has (one given now to an unnamed Linux file), then closed
    // for good (Windows renames no file open without FILE_SHARE_DELETE, as
    // QTemporaryFile opens it, and its close() keeps it open).
    const QString written = m_file->fileName();
    m_file->setAutoRemove(false);
    m_file.reset();
    if (written.isEmpty())
        return fail(error, QObject::tr("The file written could not be named."));
    if (!renameOver(written, m_path, error)) {
        QFile::remove(written);
        return false;
    }
    return true;
}

} // namespace vn::print
