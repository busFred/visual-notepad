#include "layouts/PrintRecords.h"

#include "layouts/LayoutFolder.h"

#include <QDir>
#include <QFileInfo>
#include <QObject>
#include <QTimeZone>

#include <algorithm>

namespace vn::print {

using layouts::Part;

namespace {

const QString nameKey = QStringLiteral("name");
const QString aliasKey = QStringLiteral("alias");
const QString printedKey = QStringLiteral("printed");
const QString lastPrintedKey = QStringLiteral("lastPrinted");
const QString settingsKey = QStringLiteral("settings");
const QString pagesKey = QStringLiteral("pages");
const QString versionKey = QStringLiteral("version");

std::optional<QJsonObject> readJson(const QString &folder, const QString &file)
{
    return layouts::read(folder, Part::Printing, file, QLatin1String(PrintRecords::formatName));
}

// The records' files, but for the oldest of a folder that has more in it than
// anyone's prints (made to be slow: a pack may be a stranger's).
QList<layouts::Entry> recordFiles(const QString &folder)
{
    QList<layouts::Entry> files = layouts::entries(folder, Part::Printing);
    std::stable_sort(files.begin(), files.end(),
                     [](const layouts::Entry &a, const layouts::Entry &b) { return a.modified > b.modified; });
    qint64 budget = 2 * layouts::mostBytes; // (As for reading layouts.)
    files.removeIf([&budget](const layouts::Entry &file) { return (budget -= file.size) < 0; });
    std::sort(files.begin(), files.end(), [](const layouts::Entry &a, const layouts::Entry &b) { return a.name < b.name; });
    return files;
}

std::optional<PrintRecord> recordOf(const QString &file, const QJsonObject &json)
{
    const std::optional<PrintSettings> settings = PrintSettings::fromJson(json.value(settingsKey).toObject());
    if (!settings)
        return std::nullopt;
    PrintRecord record;
    record.file = file;
    record.name = layouts::cleanName(json.value(nameKey).toString());
    if (record.name.isEmpty())
        record.name = QFileInfo(file).completeBaseName();
    record.alias = layouts::cleanName(json.value(aliasKey).toString());
    record.printed = layouts::timeFrom(json.value(printedKey));
    record.lastPrinted = layouts::timeFrom(json.value(lastPrintedKey));
    if (!record.lastPrinted.isValid())
        record.lastPrinted = record.printed;
    record.pages = qMax(0, json.value(pagesKey).toInt());
    record.settings = *settings;
    return record;
}

bool isOld(const QString &file)
{
    return file.endsWith(QLatin1String(settingsSuffix));
}

} // namespace

PrintRecords::PrintRecords(const QString &documentPath, const QString &folder)
    : m_document(documentPath)
    , m_folder(folder.isEmpty() ? layouts::folderFor(documentPath) : folder)
{
}

QList<PrintRecord> PrintRecords::list() const
{
    QList<PrintRecord> records;
    const QList<layouts::Entry> files = recordFiles(m_folder);
    for (const layouts::Entry &file : files) {
        const std::optional<QJsonObject> json = readJson(m_folder, file.name);
        if (std::optional<PrintRecord> record = json ? recordOf(file.name, *json) : std::nullopt) {
            if (!record->lastPrinted.isValid())
                record->lastPrinted = file.modified.toUTC();
            records.append(*std::move(record));
        }
    }
    for (const SettingsFile &file : settingsFiles(m_document)) {
        if (std::optional<PrintRecord> record = read(QFileInfo(file.path).fileName()))
            records.append(*std::move(record));
    }
    std::stable_sort(records.begin(), records.end(),
                     [](const PrintRecord &a, const PrintRecord &b) { return a.lastPrinted > b.lastPrinted; });
    return records;
}

std::optional<PrintRecord> PrintRecords::read(const QString &file) const
{
    if (!isOld(file)) {
        const std::optional<QJsonObject> json = readJson(m_folder, file);
        return json ? recordOf(file, *json) : std::nullopt;
    }
    for (const SettingsFile &known : settingsFiles(m_document)) {
        const QFileInfo info(known.path);
        if (info.fileName() != file)
            continue;
        const std::optional<PrintSettings> settings = readSettingsFile(known.path);
        if (!settings)
            return std::nullopt;
        PrintRecord record;
        record.file = file;
        record.name = info.completeBaseName();
        // (In whole seconds, as the records are: of one second, they come first.)
        record.printed = record.lastPrinted = QDateTime::fromSecsSinceEpoch(info.lastModified().toSecsSinceEpoch(), QTimeZone::UTC);
        record.old = true;
        record.settings = *settings;
        return record;
    }
    return std::nullopt;
}

QString PrintRecords::add(const PrintSettings &settings, QString *error) const
{
    return add(settings, QDateTime::currentDateTime(), error);
}

QString PrintRecords::add(const PrintSettings &settings, const QDateTime &now, QString *error, int pages) const
{
    // As it would be read again (a value out of its range is moved into it).
    const std::optional<PrintSettings> kept = PrintSettings::fromJson(settings.toJson(), error);
    if (!kept)
        return {};
    const QList<layouts::Entry> files = recordFiles(m_folder);
    for (const layouts::Entry &file : files) {
        std::optional<QJsonObject> json = readJson(m_folder, file.name);
        const std::optional<PrintRecord> record = json ? recordOf(file.name, *json) : std::nullopt;
        if (!record || !(record->settings == *kept))
            continue;
        json->insert(lastPrintedKey, layouts::timeText(now));
        if (pages > 0)
            json->insert(pagesKey, pages);
        else
            json->remove(pagesKey);
        return layouts::write(m_folder, Part::Printing, file.name, *json, error) ? file.name : QString();
    }
    // To the minute; with the seconds if that name is taken, then with a number.
    const QDateTime local = now.toLocalTime();
    QString name = local.toString(QStringLiteral("yyyy-MM-dd HH.mm"));
    if (layouts::isTaken(m_folder, Part::Printing, name + QStringLiteral(".json"))
        || std::any_of(files.cbegin(), files.cend(), [&](const layouts::Entry &file) {
               const std::optional<PrintRecord> record = read(file.name); // (One the user named.)
               return record && record->name == name;
           }))
        name = local.toString(QStringLiteral("yyyy-MM-dd HH.mm.ss"));
    QJsonObject json{{QStringLiteral("format"), QLatin1String(formatName)},
                     {versionKey, version},
                     {nameKey, name},
                     {printedKey, layouts::timeText(now)},
                     {lastPrintedKey, layouts::timeText(now)},
                     {settingsKey, kept->toJson()}};
    if (pages > 0)
        json.insert(pagesKey, pages);
    const QString file = layouts::writeNew(m_folder, Part::Printing, name, json, error);
    if (!file.isEmpty() && files.size() >= mostUnnamed)
        removeOldest(file);
    return file;
}

void PrintRecords::removeOldest(const QString &keep) const
{
    const auto mayGo = [](const std::optional<QJsonObject> &json) {
        return json && json->value(versionKey).toInt() <= version
               && layouts::cleanName(json->value(aliasKey).toString()).isEmpty();
    };
    QList<std::pair<QDateTime, QString>> unnamed;
    for (const layouts::Entry &file : recordFiles(m_folder)) {
        const std::optional<QJsonObject> json = readJson(m_folder, file.name);
        const std::optional<PrintRecord> record = mayGo(json) ? recordOf(file.name, *json) : std::nullopt;
        if (record && file.name != keep)
            unnamed.append({record->lastPrinted.isValid() ? record->lastPrinted : file.modified.toUTC(), file.name});
    }
    std::stable_sort(unnamed.begin(), unnamed.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (qsizetype i = mostUnnamed - 1; i < unnamed.size(); ++i) {
        // (Looked at again: named meanwhile in another window, it stays.)
        if (mayGo(readJson(m_folder, unnamed.at(i).second)))
            layouts::remove(m_folder, Part::Printing, unnamed.at(i).second);
    }
}

QString PrintRecords::rename(const QString &file, const QString &alias, QString *error) const
{
    std::optional<QJsonObject> json = isOld(file) ? std::nullopt : readJson(m_folder, file);
    const std::optional<PrintRecord> record = json ? recordOf(file, *json) : std::nullopt;
    if (!record) {
        if (error)
            *error = QObject::tr("It is not a record of a print that can be changed.");
        return {};
    }
    const QString clean = layouts::cleanName(alias);
    if (clean.isEmpty())
        json->remove(aliasKey);
    else
        json->insert(aliasKey, clean);
    if (!layouts::write(m_folder, Part::Printing, file, *json, error))
        return {};
    return layouts::rename(m_folder, Part::Printing, file, clean.isEmpty() ? record->name : clean);
}

bool PrintRecords::remove(const QString &file, QString *error) const
{
    // (Only one of ours, by what is in it.)
    if (isOld(file) || !readJson(m_folder, file)) {
        if (error)
            *error = QObject::tr("It is not a record of a print that can be changed.");
        return false;
    }
    return layouts::remove(m_folder, Part::Printing, file, error);
}

void PrintRecords::copyAll(const QString &from, const QString &to)
{
    if (!layouts::entries(to, Part::Printing).isEmpty())
        return;
    const QList<layouts::Entry> files = recordFiles(from);
    for (const layouts::Entry &file : files) {
        if (const std::optional<QJsonObject> json = readJson(from, file.name))
            layouts::writeNew(to, Part::Printing, QFileInfo(file.name).completeBaseName(), *json);
    }
}

} // namespace vn::print
