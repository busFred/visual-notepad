#include "pack/Pack.h"

#include "SafeWrite.h"
#include "Session.h"
#include "TextFile.h"
#include "layouts/LayoutFolder.h"
#include "layouts/PrintRecords.h"
#include "layouts/ReadingLayouts.h"

#include "vn_core_bridge/lib.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMutexLocker>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <exception>

namespace vn {

using layouts::Part;

namespace {

constexpr QFile::Permissions onlyOwner = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;

struct Tr
{
    Q_DECLARE_TR_FUNCTIONS(vn::Pack)
};

// The core takes and gives UTF-8.
rust::Str view(const QByteArray &utf8)
{
    return {utf8.constData(), size_t(utf8.size())};
}

QString text(const rust::String &s)
{
    return QString::fromUtf8(s.data(), qsizetype(s.size()));
}

QString packsDir()
{
    return SessionManager::dataDir() + QStringLiteral("/packs");
}

// A folder of the user's alone; false if what has the name is none.
bool makePrivate(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink() || (info.exists() && !info.isDir()))
        return false;
    if (!info.exists() && !QDir().mkdir(path, onlyOwner))
        return false;
#ifdef Q_OS_UNIX
    // (Found wider, or made so by an earlier version.)
    if (QFile::permissions(path) & ~(onlyOwner | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser))
        return QFile::setPermissions(path, onlyOwner);
#endif
    return true;
}

// This process's part of the packs folder, with a lock beside it that says
// the process is there ("<name>" and "<name>.lock"). The lock goes with the
// process, however it ends.
struct Home
{
    QString root;
    QString path;
    std::unique_ptr<QLockFile> lock;
    std::atomic_int next{0};

    // (A folder that is kept is in it still: then it stays.)
    ~Home() { QDir().rmdir(path); }
};

QMutex &homeMutex()
{
    static QMutex mutex;
    return mutex;
}

// Null, and why in *error, if it cannot be made. (Another one if the data
// folder is another now, as in tests.)
Home *home(QString *error)
{
    static std::unique_ptr<Home> made;
    const QMutexLocker locker(&homeMutex());
    const QString root = packsDir();
    if (made && made->root == root && QFileInfo(made->path).isDir())
        return made.get();
    auto now = std::make_unique<Home>();
    now->root = root;
    now->path = root + u'/' + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!QDir().mkpath(SessionManager::dataDir()) || !makePrivate(root)) {
        if (error)
            *error = Tr::tr("The folder %1 could not be made.").arg(QDir::toNativeSeparators(root));
        return nullptr;
    }
    now->lock = std::make_unique<QLockFile>(now->path + QStringLiteral(".lock"));
    now->lock->setStaleLockTime(0); // (Only when its process is gone.)
    if (!now->lock->tryLock() || !makePrivate(now->path)) {
        if (error)
            *error = Tr::tr("The folder %1 could not be made.").arg(QDir::toNativeSeparators(now->path));
        return nullptr;
    }
    made = std::move(now);
    return made.get();
}

// "<process>/<number>", and nothing that leads elsewhere.
bool isFolderName(const QString &name)
{
    const QStringList parts = name.split(u'/');
    bool number = false;
    return parts.size() == 2 && !QUuid::fromString(parts.at(0)).isNull() && parts.at(1).toInt(&number) >= 0 && number;
}

// Removes a folder and what is in it; links in it, not what they lead to.
void removeTree(const QString &path)
{
    const QFileInfo info(path);
    if (info.isDir() && !info.isSymLink() && !info.isJunction())
        QDir(path).removeRecursively();
}

QByteArray readFile(const QString &path)
{
    QFile file;
    return openRegularFile(file, path) ? file.readAll() : QByteArray();
}

QJsonObject readInfo(const QString &bundle)
{
    return QJsonDocument::fromJson(readFile(bundle + QStringLiteral("/info.json"))).object();
}

// Files in assets/, by their names from there; no links.
QStringList assetsIn(const QString &bundle)
{
    const QString folder = bundle + QStringLiteral("/assets");
    QStringList names;
    if (!QFileInfo(folder).isDir() || QFileInfo(folder).isSymLink())
        return names;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext())
        names.append(QDir(folder).relativeFilePath(it.next()));
    names.sort();
    return names;
}

// The date and time of a ZIP's entries: local, to two seconds, from 1980.
quint32 zipTime(const QDateTime &when)
{
    const QDate date = when.date();
    const QTime time = when.time();
    if (date.year() < 1980 || date.year() > 2107)
        return 0x00210000; // 1980-01-01
    return quint32((date.year() - 1980) << 25 | date.month() << 21 | date.day() << 16 | time.hour() << 11
                   | time.minute() << 5 | time.second() / 2);
}

struct SmallPart
{
    Part part;
    QLatin1String folder;
    QLatin1String format;
};

const SmallPart smallParts[] = {
    {Part::Reading, QLatin1String("reading"), QLatin1String(ReadingLayouts::formatName)},
    {Part::Printing, QLatin1String("printing"), QLatin1String(print::PrintRecords::formatName)},
};

// Our data once more in info.json, for the apps that write a pack again with
// only what the standard names in it (the text, the pictures and info.json:
// those keep other apps' keys there). Only if small.
constexpr qsizetype mostCopied = 64 * 1024;

QJsonObject copyOfLayouts(const QString &bundle)
{
    QJsonObject copy;
    qsizetype size = 0;
    for (const SmallPart &small : smallParts) {
        QJsonObject files;
        const QList<layouts::Entry> entries = layouts::entries(bundle, small.part);
        for (const layouts::Entry &entry : entries) {
            size += entry.size;
            if (size > mostCopied)
                return {};
            if (const auto json = layouts::read(bundle, small.part, entry.name, small.format))
                files.insert(entry.name, *json);
        }
        if (!files.isEmpty())
            copy.insert(small.folder, files);
    }
    return copy;
}

// Another app left the folders out: from the copy.
void restoreLayouts(const QString &bundle)
{
    for (const SmallPart &small : smallParts) {
        if (!layouts::entries(bundle, small.part).isEmpty())
            return;
    }
    const QJsonObject copy = readInfo(bundle).value(QLatin1String(Pack::identifier)).toObject();
    for (const SmallPart &small : smallParts) {
        const QJsonObject files = copy.value(small.folder).toObject();
        int most = 100;
        for (auto it = files.begin(); it != files.end() && most-- > 0; ++it) {
            const QJsonObject json = it.value().toObject();
            QString name = it.key();
            if (name.endsWith(QLatin1String(".json")) && json.value(QStringLiteral("format")).toString() == small.format) {
                name.chop(5);
                layouts::writeNew(bundle, small.part, name, json); // (The name made safe.)
            }
        }
    }
}

} // namespace

bool Pack::isPackPath(const QString &path)
{
    return path.endsWith(QLatin1String(".textpack"), Qt::CaseInsensitive);
}

std::shared_ptr<Pack> Pack::make(QString *error)
{
    Home *mine = home(error);
    if (!mine)
        return nullptr;
    const std::shared_ptr<Pack> pack(new Pack);
    const QString folder = mine->path + u'/' + QString::number(++mine->next);
    if (!QDir().mkdir(folder, onlyOwner)) {
        if (error)
            *error = Tr::tr("The folder %1 could not be made.").arg(QDir::toNativeSeparators(folder));
        return nullptr;
    }
    pack->m_folder = folder;
    return pack;
}

std::shared_ptr<Pack> Pack::unpack(const QByteArray &zip, QString *error)
{
    std::shared_ptr<Pack> pack = make(error);
    if (!pack)
        return nullptr;
    try {
        const QByteArray folder = pack->m_folder.toUtf8();
        const core::Unpacked found = core::pack_unpack(
            {reinterpret_cast<const uint8_t *>(zip.constData()), size_t(zip.size())}, view(folder));
        pack->m_root = text(found.root);
        pack->m_text = text(found.text);
        for (const rust::String &asset : found.assets)
            pack->m_savedAssets.insert(text(asset));
        pack->m_kept = int(found.kept);
        pack->m_unsafe = int(found.unsafe_names);
    } catch (const std::exception &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return nullptr;
    }
    restoreLayouts(pack->bundle());
    pack->m_savedLayouts = pack->layoutsNow();
    pack->writeState();
    return pack;
}

std::shared_ptr<Pack> Pack::create(const QString &name, QString *error)
{
    std::shared_ptr<Pack> pack = make(error);
    if (!pack || !QDir().mkdir(pack->bundle(), onlyOwner))
        return nullptr;
    // In a folder of its own in the ZIP, as the standard's example and other
    // apps have it: unpacked by hand, it is a TextBundle.
    pack->m_root = layouts::safeFileName(name) + QStringLiteral(".textbundle/");
    return pack;
}

Pack::~Pack()
{
    if (!m_folder.isEmpty() && !m_keep)
        removeTree(m_folder);
}

QString Pack::languageName() const
{
    // The text of a pack is Markdown unless its ending says otherwise.
    const QString suffix = QFileInfo(m_text).suffix().toLower();
    if (suffix == QLatin1String("txt")
        && readInfo(bundle()).value(QStringLiteral("type")).toString() == QLatin1String("net.daringfireball.markdown"))
        return QStringLiteral("text.md");
    return m_text;
}

// What is not in the folder itself, for adopt().
bool Pack::writeState() const
{
    const QJsonObject state{{QStringLiteral("root"), m_root},
                            {QStringLiteral("text"), m_text},
                            {QStringLiteral("kept"), m_kept},
                            {QStringLiteral("unsafe"), m_unsafe},
                            {QStringLiteral("stale"), m_stale},
                            {QStringLiteral("assets"), QJsonArray::fromStringList(m_savedAssets.values())}};
    return writeFileSafely(m_folder + QStringLiteral("/state.json"), QJsonDocument(state).toJson(), nullptr);
}

std::shared_ptr<Pack> Pack::adopt(const QString &folderName)
{
    if (!isFolderName(folderName))
        return nullptr;
    const QString old = packsDir() + u'/' + folderName;
    const QFileInfo info(old);
    if (!info.isDir() || info.isSymLink() || !QFileInfo(old + QStringLiteral("/bundle")).isDir())
        return nullptr;
    // (Its process may still be there: another copy of the app.)
    QLockFile lock(packsDir() + u'/' + folderName.section(u'/', 0, 0) + QStringLiteral(".lock"));
    lock.setStaleLockTime(0);
    if (!lock.tryLock())
        return nullptr;
    const QJsonObject state = QJsonDocument::fromJson(readFile(old + QStringLiteral("/state.json"))).object();
    const QString text = state.value(QStringLiteral("text")).toString();
    if (!text.startsWith(QLatin1String("text.")) || text.contains(u'/') || text.contains(u'\\'))
        return nullptr;
    Home *mine = home(nullptr);
    if (!mine)
        return nullptr;
    const QString folder = mine->path + u'/' + QString::number(++mine->next);
    if (!QDir().rename(old, folder))
        return nullptr;
    const std::shared_ptr<Pack> pack(new Pack);
    pack->m_folder = folder;
    pack->m_root = state.value(QStringLiteral("root")).toString();
    pack->m_text = text;
    pack->m_kept = state.value(QStringLiteral("kept")).toInt();
    pack->m_unsafe = state.value(QStringLiteral("unsafe")).toInt();
    pack->m_stale = state.value(QStringLiteral("stale")).toBool();
    const QJsonArray assets = state.value(QStringLiteral("assets")).toArray();
    for (const QJsonValue &asset : assets)
        pack->m_savedAssets.insert(asset.toString());
    // (m_savedLayouts stays empty: whether the pack has them is not known.)
    return pack;
}

QString Pack::folderName() const
{
    return m_folder.section(u'/', -2);
}

void Pack::removeLeftovers(const QSet<QString> &keep)
{
    const QDir packs(packsDir());
    if (QFileInfo(packs.path()).isSymLink())
        return;
    const QStringList names = packs.entryList(QDir::Dirs | QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QString &entry : names) {
        const QString name = entry.section(u'.', 0, 0);
        if (QUuid::fromString(name).isNull() || (entry != name && entry != name + QStringLiteral(".lock")))
            continue; // (Not ours.)
        if (!QFileInfo::exists(packs.filePath(entry)))
            continue; // (Removed with its other half.)
        QLockFile lock(packs.filePath(name + QStringLiteral(".lock")));
        lock.setStaleLockTime(0);
        if (!lock.tryLock())
            continue; // In use, by this process or another.
        const QDir folder(packs.filePath(name));
        if (!QFileInfo(folder.path()).isSymLink()) {
            const QStringList numbers = folder.entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
            for (const QString &number : numbers) {
                if (!keep.contains(name + u'/' + number))
                    removeTree(folder.filePath(number));
            }
            packs.rmdir(name); // (Only if nothing is left in it.)
        }
        // (The lock file goes with the lock.)
    }
}

std::optional<QByteArray> Pack::savedText(QString *error) const
{
    if (const QMutexLocker locker(&m_mutex); m_unwritten || m_stale) {
        if (!m_unwritten && error)
            *error = Tr::tr("Its unpacked files are gone.");
        return m_unwritten;
    }
    QFile file;
    if (!openRegularFile(file, textPath(), error))
        return std::nullopt;
    return file.readAll();
}

void Pack::setSaved(const std::optional<QByteArray> &text)
{
    const QMutexLocker locker(&m_mutex);
    m_savedAssets = m_builtAssets;
    m_savedLayouts = m_builtLayouts;
    // The pack has it, the folder may not: a full disk, or a file held open.
    // The older text there must not pass for the saved one after a restart:
    // it goes, and the state says so if it cannot.
    if (text) {
        m_stale = !writeFileSafely(textPath(), *text, nullptr);
        m_unwritten = m_stale ? text : std::nullopt;
        if (m_stale)
            QFile::remove(textPath());
    }
    writeState();
}

QStringList Pack::assets(const QString &content) const
{
    QStringList names = assetsIn(bundle());
    const QMutexLocker locker(&m_mutex);
    names.removeIf([&](const QString &name) {
        // (As it is written in an address, or by hand.)
        return !m_savedAssets.contains(name) && !content.contains(name) && !content.contains(pack::assetAddress(name));
    });
    return names;
}

QByteArray Pack::layoutsNow() const
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const SmallPart &small : smallParts) {
        const QList<layouts::Entry> entries = layouts::entries(bundle(), small.part);
        for (const layouts::Entry &entry : entries) {
            hash.addData(small.folder.toString().toUtf8() + '/' + entry.name.toUtf8() + '\0');
            hash.addData(readFile(layouts::partPath(bundle(), small.part) + u'/' + entry.name));
            hash.addData(QByteArrayView("\0", 1));
        }
    }
    return hash.result();
}

bool Pack::layoutsChanged() const
{
    const QByteArray now = layoutsNow();
    const QMutexLocker locker(&m_mutex);
    return now != m_savedLayouts;
}

// info.json as the pack is to have it: what is in it stays (other apps' keys
// too), and it is only written anew if our copy in it changes.
QByteArray Pack::info() const
{
    const QByteArray there = readFile(bundle() + QStringLiteral("/info.json"));
    QJsonObject json = QJsonDocument::fromJson(there).object();
    const QString key = QLatin1String(identifier);
    QJsonObject copy = copyOfLayouts(bundle());
    if (!copy.isEmpty()) {
        QJsonObject own = json.value(key).toObject(); // (What a newer version put there.)
        for (const SmallPart &small : smallParts)
            own.remove(small.folder);
        for (auto it = copy.begin(); it != copy.end(); ++it)
            own.insert(it.key(), it.value());
        own.insert(QStringLiteral("version"), qMax(1, own.value(QStringLiteral("version")).toInt()));
        copy = own;
    }
    if (!there.isEmpty() && !json.isEmpty() && json.value(key).toObject() == copy)
        return there;
    if (json.isEmpty()) {
        const bool markdown = QFileInfo(m_text).suffix().compare(QLatin1String("txt"), Qt::CaseInsensitive) != 0;
        json = {{QStringLiteral("version"), 2},
                {QStringLiteral("type"), markdown ? QStringLiteral("net.daringfireball.markdown") : QStringLiteral("public.plain-text")},
                {QStringLiteral("transient"), false},
                {QStringLiteral("creatorIdentifier"), key}};
    }
    if (copy.isEmpty())
        json.remove(key);
    else
        json.insert(key, copy);
    return QJsonDocument(json).toJson();
}

std::optional<QByteArray> Pack::build(const std::optional<QByteArray> &text, const QString &content, QString *error)
{
    const QByteArray layouts = layoutsNow(); // (Before it is read: a change meanwhile is not in it.)
    rust::Vec<core::PackPart> parts;
    const auto add = [&](const QString &name, const QString &file, const QByteArray &bytes) {
        core::PackPart part;
        const QByteArray utf8 = name.toUtf8();
        const QByteArray path = file.toUtf8();
        part.name = rust::String(utf8.constData(), size_t(utf8.size()));
        part.file = rust::String(path.constData(), size_t(path.size()));
        part.bytes.reserve(size_t(bytes.size()));
        std::copy(bytes.cbegin(), bytes.cend(), std::back_inserter(part.bytes));
        parts.push_back(std::move(part));
    };
    add(QStringLiteral("info.json"), {}, info());
    if (text) {
        add(m_text, {}, *text);
    } else {
        const auto [unwritten, stale] = (QMutexLocker(&m_mutex), std::pair(m_unwritten, m_stale));
        if (stale && !unwritten) {
            if (error)
                *error = Tr::tr("Its unpacked files are gone.");
            return std::nullopt;
        }
        add(m_text, unwritten ? QString() : textPath(), unwritten.value_or(QByteArray()));
    }
    const QStringList names = assets(text ? content : QString());
    for (const QString &name : names)
        add(QStringLiteral("assets/") + name, bundle() + QStringLiteral("/assets/") + name, {});
    for (const SmallPart &small : smallParts) {
        const QList<layouts::Entry> entries = layouts::entries(bundle(), small.part);
        for (const layouts::Entry &entry : entries) {
            add(small.folder.toString() + u'/' + entry.name, layouts::partPath(bundle(), small.part) + u'/' + entry.name, {});
        }
    }
    try {
        const QByteArray kept = m_kept > 0 ? readFile(m_folder + QStringLiteral("/kept.zip")) : QByteArray();
        if (m_kept > 0 && kept.isEmpty()) {
            if (error)
                *error = Tr::tr("Its unpacked files are gone.");
            return std::nullopt;
        }
        const QByteArray root = m_root.toUtf8();
        const rust::Vec<uint8_t> zip = core::pack_build(
            view(root), parts, {reinterpret_cast<const uint8_t *>(kept.constData()), size_t(kept.size())},
            zipTime(QDateTime::currentDateTime()));
        const QMutexLocker locker(&m_mutex);
        m_builtAssets = QSet<QString>(names.cbegin(), names.cend());
        m_builtLayouts = layouts;
        return QByteArray(reinterpret_cast<const char *>(zip.data()), qsizetype(zip.size()));
    } catch (const std::exception &e) {
        if (error)
            *error = QString::fromUtf8(e.what());
        return std::nullopt;
    }
}

namespace pack {

QString safeAssetName(const QString &name)
{
    // (safeFileName cuts a long name at its end: not its ending.)
    const qsizetype dot = name.lastIndexOf(u'.');
    if (dot <= 0 || name.size() - dot > 12)
        return layouts::safeFileName(name);
    QString suffix = layouts::safeFileName(name.mid(dot + 1));
    return layouts::safeFileName(name.left(dot).left(64)) + u'.' + suffix;
}

QString freeName(const QString &name, const QSet<QString> &taken)
{
    if (!taken.contains(name.toCaseFolded()))
        return name;
    const qsizetype dot = name.lastIndexOf(u'.');
    const QString base = dot > 0 ? name.left(dot) : name;
    const QString suffix = dot > 0 ? name.mid(dot) : QString();
    for (int i = 2;; ++i) {
        const QString next = base + u'-' + QString::number(i) + suffix;
        if (!taken.contains(next.toCaseFolded()))
            return next;
    }
}

QString freeAssetName(const QString &bundle, const QString &name)
{
    QSet<QString> taken;
    const QStringList there = QDir(bundle + QStringLiteral("/assets"))
                                  .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QString &other : there)
        taken.insert(other.toCaseFolded());
    return freeName(safeAssetName(name), taken);
}

QString assetAddress(const QString &name)
{
    // What Markdown or HTML would read as something else; other letters stay
    // for people to read.
    QString address = QStringLiteral("assets/");
    for (const QChar c : name) {
        if (c.unicode() <= 0x20 || QStringLiteral("%()<>[]\"'&#?\\*`|{}^").contains(c))
            address += QString::fromLatin1(QUrl::toPercentEncoding(QString(c)));
        else
            address += c;
    }
    return address;
}

QString addAsset(const QString &bundle, const QString &path, QString *error)
{
    QFile source;
    if (!openRegularFile(source, path, error))
        return {};
    const QByteArray bytes = source.readAll();
    if (source.error() != QFileDevice::NoError) {
        if (error)
            *error = source.errorString();
        return {};
    }
    const QString folder = bundle + QStringLiteral("/assets");
    const QString same = safeAssetName(QFileInfo(path).fileName());
    if (QFileInfo(folder + u'/' + same).size() == bytes.size() && readFile(folder + u'/' + same) == bytes)
        return same;
    const QString name = freeAssetName(bundle, same);
    if (!makePrivate(folder)) {
        if (error)
            *error = Tr::tr("The folder %1 could not be made.").arg(QStringLiteral("assets"));
        return {};
    }
    return writeFileSafely(folder + u'/' + name, bytes, error) ? name : QString();
}

} // namespace pack

} // namespace vn
