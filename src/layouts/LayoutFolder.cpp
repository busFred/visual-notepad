#include "layouts/LayoutFolder.h"

#include "print/ReplacingFile.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QObject>
#include <QSet>
#include <QTimeZone>

#include <algorithm>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vn::layouts {

namespace {

const QString suffix = QStringLiteral(".json");

bool fail(QString *error, const QString &reason)
{
    if (error)
        *error = reason;
    return false;
}

bool isLink(const QFileInfo &info)
{
    // (isSymLink is true of Windows shortcuts too; a junction is another
    // way for a folder to be elsewhere.)
    return info.isSymLink() || info.isJunction();
}

bool isRealFolder(const QString &path)
{
    const QFileInfo info(path);
    return !isLink(info) && info.isDir();
}

// Both folders are there, and are folders themselves.
bool isUsable(const QString &folder, Part part)
{
    return !folder.isEmpty() && isRealFolder(folder) && isRealFolder(partPath(folder, part));
}

// A name of a file in a part, not a way out of it.
bool isPlainName(const QString &name)
{
    return name.endsWith(suffix) && !name.contains(u'/') && !name.contains(u'\\') && !name.contains(u':')
           && !name.contains(QChar(0));
}

bool makeFolders(const QString &folder, Part part, QString *error)
{
    if (folder.isEmpty())
        return fail(error, QObject::tr("The document has no file yet."));
    for (const QString &path : {folder, partPath(folder, part)}) {
        const QFileInfo info(path);
        if (isLink(info))
            return fail(error, QObject::tr("%1 is a link to another place.").arg(info.fileName()));
        if (info.isDir())
            continue;
        if (info.exists())
            return fail(error, QObject::tr("%1 is a file, not a folder.").arg(info.fileName()));
        // (Only the last step of the path: the document's folder is there.)
        if (!QDir().mkdir(path) && !isRealFolder(path))
            return fail(error, QObject::tr("The folder %1 could not be made.").arg(info.fileName()));
    }
    return true;
}

std::optional<QByteArray> bytesOf(const QJsonObject &json, QString *error)
{
    QByteArray bytes = QJsonDocument(json).toJson(QJsonDocument::Indented);
    if (bytes.size() > mostBytes) {
        fail(error, QObject::tr("It is too large to save."));
        return std::nullopt;
    }
    return bytes;
}

// The names the part has now, whatever they are (a link, a folder), in one
// case: "A.json" and "a.json" are one file on Windows and macOS.
QSet<QString> takenNames(const QString &folder, Part part)
{
    QSet<QString> names;
    const QStringList all = QDir(partPath(folder, part)).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                                                                    | QDir::NoDotAndDotDot);
    for (const QString &name : all)
        names.insert(name.toCaseFolded());
    return names;
}

// `base`.json, or the first of "base (2)".json, ... that is not taken.
QString freeName(const QSet<QString> &taken, const QString &base)
{
    QString name = base + suffix;
    for (int i = 2; taken.contains(name.toCaseFolded()); ++i)
        name = QStringLiteral("%1 (%2)").arg(base).arg(i) + suffix;
    return name;
}

} // namespace

QString folderFor(const QString &documentPath)
{
    return documentPath.isEmpty() ? QString() : documentPath + QStringLiteral(".layout");
}

QString partPath(const QString &folder, Part part)
{
    return folder + (part == Part::Reading ? QStringLiteral("/reading") : QStringLiteral("/printing"));
}

QList<Entry> entries(const QString &folder, Part part)
{
    QList<Entry> result;
    if (!isUsable(folder, part))
        return result;
    QFileInfoList files;
    // (Of a folder with far more in it than anyone has made, not all: this is
    // asked again each time a window comes to the front.)
    for (QDirIterator all(partPath(folder, part), {u'*' + suffix}, QDir::Files | QDir::Hidden);
         files.size() < 10 * mostFiles && all.hasNext();)
        files.append(all.nextFileInfo());
    // (Newest first, for the limit.)
    std::sort(files.begin(), files.end(), [](const QFileInfo &a, const QFileInfo &b) { return a.lastModified() > b.lastModified(); });
    for (const QFileInfo &file : files) {
        if (result.size() >= mostFiles)
            break;
        if (!isLink(file) && file.isFile() && file.size() <= mostBytes)
            result.append({file.fileName(), file.lastModified(), file.size()});
    }
    std::sort(result.begin(), result.end(), [](const Entry &a, const Entry &b) { return a.name < b.name; });
    return result;
}

std::optional<QJsonObject> read(const QString &folder, Part part, const QString &name, const QString &format)
{
    if (!isPlainName(name) || !isUsable(folder, part))
        return std::nullopt;
    const QString path = partPath(folder, part) + u'/' + name;
    if (isLink(QFileInfo(path)))
        return std::nullopt;
    QFile file(path);
#ifdef Q_OS_UNIX
    // Decided on the file opened, not on the name: no link, and never a pipe
    // or a device, which could keep the window waiting.
    const int handle = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (handle < 0)
        return std::nullopt;
    struct stat status;
    if (::fstat(handle, &status) != 0 || !S_ISREG(status.st_mode)
        || !file.open(handle, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(handle);
        return std::nullopt;
    }
#else
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
#endif
    if (file.size() > mostBytes)
        return std::nullopt;
    const QByteArray data = file.read(mostBytes + 1);
    if (data.size() > mostBytes)
        return std::nullopt;
    const QJsonDocument document = QJsonDocument::fromJson(data);
    if (!document.isObject() || document.object().value(QStringLiteral("format")).toString() != format)
        return std::nullopt;
    return document.object();
}

bool isTaken(const QString &folder, Part part, const QString &name)
{
    const QFileInfo info(partPath(folder, part) + u'/' + name);
    return info.exists() || info.isSymLink();
}

bool isGone(const QString &folder, Part part, const QString &name)
{
    const auto isOpen = [](const QFileInfo &info) {
#ifdef Q_OS_UNIX
        if (!info.isExecutable()) // (To look a name up in it.)
            return false;
#endif
        return info.isDir() && info.isReadable();
    };
    if (!isOpen(QFileInfo(QFileInfo(folder).absolutePath())))
        return false;
    for (const QString &path : {folder, partPath(folder, part)}) {
        const QFileInfo info(path);
        if (!info.exists() && !info.isSymLink())
            return true;
        if (!isOpen(info))
            return false;
    }
    return !isTaken(folder, part, name);
}

bool write(const QString &folder, Part part, const QString &name, const QJsonObject &json, QString *error)
{
    const std::optional<QByteArray> bytes = bytesOf(json, error);
    if (!bytes || !makeFolders(folder, part, error))
        return false;
    if (!isPlainName(name))
        return fail(error, QObject::tr("It is not a name for a file."));
    print::ReplacingFile file(partPath(folder, part) + u'/' + name);
    if (!file.open(error))
        return false;
    if (file.device()->write(*bytes) != bytes->size())
        return fail(error, file.device()->errorString());
    return file.commit(error);
}

QString writeNew(const QString &folder, Part part, const QString &name, const QJsonObject &json, QString *error)
{
    if (!bytesOf(json, error) || !makeFolders(folder, part, error))
        return {}; // (No name taken for nothing.)
    const QString base = safeFileName(name);
    QSet<QString> taken = takenNames(folder, part);
    // The name taken first, by an empty file that only comes to be if there is
    // none; then written whole over it. (Another program may be as quick.)
    for (int tries = 0; tries < 20; ++tries) {
        const QString file = freeName(taken, base);
        QFile reserved(partPath(folder, part) + u'/' + file);
        if (!reserved.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            if (!QFileInfo::exists(reserved.fileName()) && !QFileInfo(reserved.fileName()).isSymLink()) {
                fail(error, reserved.errorString());
                return {};
            }
            taken.insert(file.toCaseFolded());
            continue;
        }
        reserved.close();
        if (write(folder, part, file, json, error))
            return file;
        QFile::remove(reserved.fileName());
        return {};
    }
    fail(error, QObject::tr("No free name was found for it."));
    return {};
}

QString rename(const QString &folder, Part part, const QString &from, const QString &to)
{
    if (!isPlainName(from) || !isUsable(folder, part))
        return from;
    const QString base = safeFileName(to);
    QSet<QString> taken = takenNames(folder, part);
    taken.remove(from.toCaseFolded()); // (Its own: "a" to "A", or the same.)
    const QString name = freeName(taken, base);
    const QDir dir(partPath(folder, part));
    if (name == from || isLink(QFileInfo(dir.filePath(from))))
        return from;
    // (QFile::rename replaces nothing.)
    return QFile::rename(dir.filePath(from), dir.filePath(name)) ? name : from;
}

bool remove(const QString &folder, Part part, const QString &name, QString *error)
{
    if (!isPlainName(name) || !isUsable(folder, part))
        return fail(error, QObject::tr("It is not there any more."));
    QFile file(partPath(folder, part) + u'/' + name);
    if (isLink(QFileInfo(file.fileName())))
        return fail(error, QObject::tr("It is a link to another file."));
    if (!file.remove())
        return fail(error, file.errorString());
    // (rmdir takes only an empty folder.)
    if (QDir().rmdir(partPath(folder, part)))
        QDir().rmdir(folder);
    return true;
}

QString safeFileName(const QString &name)
{
    QString safe;
    for (const QChar c : name.normalized(QString::NormalizationForm_C)) {
        const bool refused = c.unicode() < 0x20 || c.unicode() == 0x7f || QStringLiteral("<>:\"/\\|?*").contains(c);
        // (What does not show, or turns the text around, would mislead.)
        if (c.category() == QChar::Other_Format || c.category() == QChar::Other_NotAssigned)
            continue;
        safe += refused || c.category() == QChar::Other_Control || c.category() == QChar::Separator_Line
                        || c.category() == QChar::Separator_Paragraph
                    ? QChar(u'_')
                    : c;
    }
    safe = safe.trimmed();
    // At most 80 characters and 200 bytes: the systems take 255 of one or the
    // other, and " (2)", ".json" and the name while writing come on top.
    while (safe.size() > 80 || safe.toUtf8().size() > 200)
        safe.chop(safe.size() > 1 && safe.back().isLowSurrogate() ? 2 : 1);
    // Windows drops dots and spaces at the end; a dot at the start hides a
    // file elsewhere.
    while (safe.endsWith(u'.') || safe.endsWith(u' '))
        safe.chop(1);
    if (safe.startsWith(u'.'))
        safe[0] = u'_';
    // Names of devices on Windows, whatever follows a dot.
    static const QSet<QString> devices = [] {
        QSet<QString> names{QStringLiteral("CON"), QStringLiteral("PRN"),    QStringLiteral("AUX"),
                            QStringLiteral("NUL"), QStringLiteral("CONIN$"), QStringLiteral("CONOUT$")};
        for (const QChar digit : QStringLiteral("123456789\u00b9\u00b2\u00b3")) {
            names.insert(QStringLiteral("COM") + digit);
            names.insert(QStringLiteral("LPT") + digit);
        }
        return names;
    }();
    if (devices.contains(safe.section(u'.', 0, 0).trimmed().toUpper()))
        safe.prepend(u'_');
    return safe.isEmpty() ? QStringLiteral("_") : safe;
}

QString cleanName(const QString &name)
{
    QString clean = name.normalized(QString::NormalizationForm_C).simplified();
    clean.removeIf([](QChar c) { return !c.isPrint() && !c.isSurrogate(); });
    clean = clean.left(mostNameLength);
    if (clean.endsWith(u' '))
        clean.chop(1);
    if (!clean.isEmpty() && clean.back().isHighSurrogate())
        clean.chop(1);
    return clean;
}

QString timeText(const QDateTime &time)
{
    return time.isValid() ? time.toUTC().toString(Qt::ISODate) : QString();
}

QDateTime timeFrom(const QJsonValue &value)
{
    const QDateTime time = QDateTime::fromString(value.toString(), Qt::ISODate);
    return time.isValid() ? time.toUTC() : QDateTime();
}

} // namespace vn::layouts
