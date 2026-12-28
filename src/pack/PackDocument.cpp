#include "pack/PackDocument.h"

#include "TextFile.h"
#include "layouts/LayoutFolder.h"
#include "layouts/PrintRecords.h"
#include "markdown/BlockRenderer.h"
#include "markdown/FigureIndex.h"
#include "markdown/MarkdownEditing.h"
#include "pack/Pack.h"
#include "print/MarkdownPrint.h"
#include "print/ReplacingFile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <functional>
#include <map>

namespace vn::pack {

using layouts::Part;

namespace {

struct Tr
{
    Q_DECLARE_TR_FUNCTIONS(vn::Pack)
};

rust::Str view(const QByteArray &utf8)
{
    return {utf8.constData(), size_t(utf8.size())};
}

QString text(const rust::String &s)
{
    return QString::fromUtf8(s.data(), qsizetype(s.size()));
}

// Of what the pack keeps as it is: on the web, or carried in the text.
bool staysAsWritten(const QUrl &url, const QString &address)
{
    const QString scheme = url.scheme().toLower();
    return address.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)
           || ((scheme == QLatin1String("http") || scheme == QLatin1String("https")) && !md::mayNameOtherMachine(address));
}

// By what is in the file, not by its name: any file can be given as a picture.
bool isPicture(const QString &path)
{
    QFile file;
    if (!openRegularFile(file, path))
        return false;
    QImageReader reader(&file);
    reader.setDecideFormatFromContent(true);
    return reader.canRead();
}

// The last part of an address, without what a web address has after it.
QString nameIn(const QString &address)
{
    QString name = QUrl::fromPercentEncoding(address.toUtf8());
    name.replace(u'\\', u'/');
    name = name.section(u'/', -1);
    return name.isEmpty() ? QStringLiteral("picture") : name;
}

bool isInside(const QString &file, const QString &folder)
{
    if (folder.isEmpty())
        return false;
    const QString root = QFileInfo(folder).canonicalFilePath();
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
    return !root.isEmpty() && file.startsWith(root.endsWith(u'/') ? root : root + u'/', sensitivity);
}

struct DocumentFigure
{
    Plan::Figure figure;
    int line; // From 1
};

QList<DocumentFigure> figuresOf(const rust::Vec<core::Block> &blocks)
{
    QList<DocumentFigure> all;
    QHash<QString, int> counts;
    for (const core::Block &block : blocks) {
        for (const figures::Found &found : figures::find(block))
            all.append({{found.id, ++counts[found.id]}, int(block.first_line) + 1});
    }
    return all;
}

// Links to files on this computer, as the text has them; not those `isPacked`
// says are of files that go in.
void findLinks(const QString &text, const rust::Vec<core::Block> &blocks, const QSet<QString> &pictures,
               const std::function<bool(const QString &path)> &isPacked, Plan &plan)
{
    QStringList targets;
    for (const md::LinkTarget &target : md::linkTargets(text))
        targets.append(target.dest);
    // (Those of HTML.)
    static const QRegularExpression href(QStringLiteral("<a\\s[^>]*?href\\s*=\\s*(\"[^\"]*\"|'[^']*'|[^\\s>]+)"),
                                         QRegularExpression::CaseInsensitiveOption);
    for (const core::Block &block : blocks) {
        if (block.kind != core::BlockKind::Html)
            continue;
        const QString html = QString::fromUtf8(block.html.data(), qsizetype(block.html.size()));
        for (auto it = href.globalMatch(html); it.hasNext();) {
            QString value = it.next().captured(1);
            if (value.startsWith(u'"') || value.startsWith(u'\''))
                value = value.mid(1, value.size() - 2);
            targets.append(figures::attributeText(value.toStdString()));
        }
    }
    QSet<QString> seen;
    for (const QString &target : std::as_const(targets)) {
        const QUrl url(target);
        const QString scheme = url.scheme().toLower();
        const bool file = scheme == QLatin1String("file");
        if (target.isEmpty() || target.startsWith(u'#') || pictures.contains(target)
            || (scheme.size() > 1 && !file)) // (One letter: a drive.)
            continue;
        const QString path = file ? url.toLocalFile() : QUrl::fromPercentEncoding(target.section(u'#', 0, 0).toUtf8());
        if (seen.contains(path))
            continue;
        seen.insert(path);
        if (isPacked(path))
            continue;
        plan.links.append(path);
        if (file || QDir::isAbsolutePath(path) || path.startsWith(u'~') || path.startsWith(u'\\')
            || QRegularExpression(QStringLiteral("^[A-Za-z]:")).match(path).hasMatch())
            plan.fullPaths.append(path);
    }
}

// "figure-3-1a2b3c4d": which kind it is, and its hash.
QString keyOf(const QString &itemId)
{
    return itemId.section(u'-', 0, 0) + u'-' + itemId.section(u'-', 2);
}

void mapItems(const QString &before, const QString &after, Plan &plan)
{
    print::MarkdownSource::Options options;
    options.groupsOfAnySize = true; // (The pictures are not in the pack yet.)
    const auto from = print::MarkdownSource::documentItems(before, options);
    const auto to = print::MarkdownSource::documentItems(after, options);
    if (from.size() != to.size())
        return;
    const auto put = [&](const QString &key, const QString &value) {
        if (!key.isEmpty() && !plan.items.contains(key))
            plan.items.insert(key, value);
    };
    for (qsizetype i = 0; i < from.size(); ++i) {
        put(from.at(i).id, to.at(i).id);
        put(from.at(i).earlierId, to.at(i).id);
    }
    // (Printed when the figures before it were others: by what it shows.)
    for (qsizetype i = 0; i < from.size(); ++i) {
        put(keyOf(from.at(i).id), to.at(i).id);
        if (!from.at(i).earlierId.isEmpty())
            put(keyOf(from.at(i).earlierId), to.at(i).id);
    }
}

// Names for a message: some of them, and how many more there are.
QString namesIn(const QStringList &names, const QString &separator, qsizetype most)
{
    QStringList shown;
    for (const QString &name : names.first(qMin(most, names.size())))
        shown.append(name.size() > 120 ? name.left(60) + QChar(0x2026) + name.right(59) : name);
    QString text = shown.join(separator);
    if (names.size() > most)
        text += separator + Tr::tr("and %1 more").arg(names.size() - most);
    return text;
}

// A layout's JSON with the figures as the packed text has them. Anything in
// it that names a figure as "pictures" does is changed so, wherever it is: a
// newer version's too. Undefined: a figure the document has not.
QJsonValue withFigures(const QJsonValue &value, const Plan &plan)
{
    if (value.isArray()) {
        QJsonArray array;
        for (const QJsonValue &entry : value.toArray()) {
            if (const QJsonValue changed = withFigures(entry, plan); !changed.isUndefined())
                array.append(changed);
        }
        return array;
    }
    if (!value.isObject())
        return value;
    QJsonObject object = value.toObject();
    const QString address = object.value(QStringLiteral("address")).toString();
    const QString hash = object.value(QStringLiteral("addressHash")).toString();
    const QString diagram = object.value(QStringLiteral("diagram")).toString();
    const QString id = !address.isEmpty()   ? figures::pictureId(address)
                       : !hash.isEmpty()    ? QStringLiteral("p#") + hash
                       : !diagram.isEmpty() ? QStringLiteral("d:") + diagram
                                            : QString();
    if (id.isEmpty()) {
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it->isObject() || it->isArray()) {
                const QJsonValue changed = withFigures(*it, plan);
                *it = changed.isUndefined() ? QJsonValue() : changed;
            }
        }
        return object;
    }
    const auto figure = plan.figures.constFind({id, qMax(1, object.value(QStringLiteral("which")).toInt(1))});
    if (figure == plan.figures.cend())
        return QJsonValue(QJsonValue::Undefined);
    for (const char *key : {"address", "addressHash", "diagram", "which", "goneSince"})
        object.remove(QLatin1String(key));
    object.insert(QLatin1String(figure->first.startsWith(QLatin1String("p:"))   ? "address"
                                : figure->first.startsWith(QLatin1String("p#")) ? "addressHash"
                                                                                : "diagram"),
                  figure->first.mid(2));
    if (figure->second > 1)
        object.insert(QStringLiteral("which"), figure->second);
    return object;
}

// A record of a print, its choices for figures and tables given to those of
// the packed text.
QJsonObject withItems(QJsonObject record, const Plan &plan)
{
    QJsonObject settings = record.value(QStringLiteral("settings")).toObject();
    QJsonArray items = settings.value(QStringLiteral("items")).toArray();
    if (items.isEmpty())
        return record;
    for (qsizetype i = 0; i < items.size(); ++i) {
        QJsonObject item = items.at(i).toObject();
        const auto packed = [&plan](const QString &id) { return plan.items.value(id, plan.items.value(keyOf(id), id)); };
        item.insert(QStringLiteral("id"), packed(item.value(QStringLiteral("id")).toString()));
        // A group's pictures: it is found by them, whatever its own id.
        for (const QString &key : {QStringLiteral("pictures"), QStringLiteral("order")}) {
            if (!item.value(key).isArray())
                continue;
            QJsonArray ids = item.value(key).toArray();
            for (QJsonValueRef id : ids)
                id = packed(id.toString());
            item.insert(key, ids);
        }
        items.replace(i, item);
    }
    settings.insert(QStringLiteral("items"), items);
    record.insert(QStringLiteral("settings"), settings);
    return record;
}

} // namespace

Plan plan(const QString &document, const QString &baseDirectory, const core::RenderOptions &options, const Pack *source)
{
    Plan plan;
    const QByteArray utf8 = document.toUtf8();
    const rust::Vec<core::PictureSpan> spans = core::picture_spans(view(utf8), options);

    // An address for each picture from this computer: its file's in the
    // pack, or (if there is none) one that is free there.
    rust::Vec<rust::String> addresses;
    QSet<QString> taken;                // Names in assets/, folded.
    QHash<QString, QString> byFile;     // The address of each file that goes in.
    QHash<QString, QString> byAddress;  // Of each picture, by its own address.
    QSet<QString> assets;
    QSet<QString> stay; // The ids of those that keep their addresses.
    const auto newAddress = [&](const QString &wanted) {
        const QString name = freeName(safeAssetName(wanted), taken);
        taken.insert(name.toCaseFolded());
        assets.insert(assetAddress(name));
        return name;
    };
    // The files of an open pack, which keep their names: a link to one, or a
    // picture whose address cannot be changed, leads to it in the copy too.
    QStringList unused = source ? source->assets(document) : QStringList();
    const QSet<QString> inPack(unused.cbegin(), unused.cend());
    for (const QString &name : std::as_const(inPack)) {
        taken.insert(name.toCaseFolded());
        taken.insert(name.section(u'/', 0, 0).toCaseFolded());
    }
    const QString assetsOfPack = source ? QFileInfo(source->bundle() + QStringLiteral("/assets")).canonicalFilePath() : QString();
    // The name in assets/ of the file at this path; empty: none of the pack's.
    const auto nameInPack = [&](const QString &path) {
        const QString file = path.isEmpty() || assetsOfPack.isEmpty() ? QString() : QFileInfo(path).canonicalFilePath();
        const QString name = file.startsWith(assetsOfPack + u'/') ? file.mid(assetsOfPack.size() + 1) : QString();
        return inPack.contains(name) ? name : QString();
    };
    const auto use = [&](const QString &name, bool picture) {
        if (!unused.removeOne(name))
            return; // (In already.)
        const QString file = assetsOfPack + u'/' + name;
        (picture && isPicture(file) ? plan.pictures : plan.files).append({file, name, false});
    };
    for (const core::PictureSpan &span : spans) {
        const std::string raw(span.dest.data(), span.dest.size());
        const QString address = span.html ? figures::attributeText(raw) : QString::fromStdString(raw);
        const QUrl url(address);
        QString changed;
        if (address.isEmpty() || staysAsWritten(url, address)) {
            stay.insert(figures::pictureId(address));
            stay.insert(figures::pictureId(QString::fromLatin1(url.toEncoded())));
        } else if (const auto known = byAddress.constFind(address); known != byAddress.cend()) {
            changed = *known;
        } else {
            const QString path = localPicturePath(url, baseDirectory);
            const QString file = path.isEmpty() ? QString() : QFileInfo(path).canonicalFilePath();
            if (const QString name = nameInPack(path); !name.isEmpty()) {
                use(name, true);
                assets.insert(assetAddress(name));
                // (As it is written, unless that says more than its name.)
                if (QUrl::fromPercentEncoding(address.toUtf8()) != QStringLiteral("assets/") + name)
                    changed = assetAddress(name);
            } else if (!file.isEmpty() && byFile.contains(file)) {
                changed = byFile.value(file);
            } else if (!file.isEmpty() && isPicture(file)) {
                const QString name = newAddress(QFileInfo(path).fileName());
                changed = assetAddress(name);
                byFile.insert(file, changed);
                plan.pictures.append({file, name, !isInside(file, baseDirectory)});
            } else {
                plan.missing.append(address);
                changed = assetAddress(newAddress(nameIn(address)));
            }
            byAddress.insert(address, changed);
        }
        const QByteArray bytes = changed.toUtf8();
        addresses.push_back(rust::String(bytes.constData(), size_t(bytes.size())));
    }

    const core::Repointed repointed = core::repoint_pictures(view(utf8), options, addresses);
    plan.text = text(repointed.text);

    // What it shows now, checked against what it showed: any picture whose
    // address the parser does not tell is still as it was.
    const QByteArray packed = plan.text.toUtf8();
    const rust::Vec<core::Block> blocks = core::blocks(view(packed), options);
    const QList<DocumentFigure> before = figuresOf(core::blocks(view(utf8), options));
    const QList<DocumentFigure> after = figuresOf(blocks);
    QSet<QString> known;
    for (const QString &asset : std::as_const(assets))
        known.insert(figures::pictureId(asset));
    if (before.size() == after.size()) {
        for (qsizetype i = 0; i < before.size(); ++i)
            plan.figures.insert(before.at(i).figure, after.at(i).figure);
    }
    const auto unchanged = [&](int line) {
        if (!plan.unchanged.contains(line))
            plan.unchanged.append(line);
    };
    for (const DocumentFigure &figure : after) {
        const QString &id = figure.figure.first;
        // (In the renderer's HTML the address is percent-encoded.)
        const QString decoded = QUrl::fromPercentEncoding(id.toUtf8());
        const bool isKnown = known.contains(id) || std::any_of(known.cbegin(), known.cend(), [&](const QString &other) {
                                 return QUrl::fromPercentEncoding(other.toUtf8()) == decoded;
                             });
        if (id.startsWith(QLatin1String("d:")) || isKnown || stay.contains(id)
            || id.startsWith(QLatin1String("p:http:"), Qt::CaseInsensitive)
            || id.startsWith(QLatin1String("p:https:"), Qt::CaseInsensitive))
            continue;
        // (Not changed, and right as it is in a copy of a pack.)
        if (const QString name = id.startsWith(QLatin1String("p:")) ? nameInPack(localPicturePath(QUrl(id.mid(2)), baseDirectory))
                                                                    : QString();
            !name.isEmpty()) {
            use(name, true);
            continue;
        }
        unchanged(figure.line);
    }
    for (const size_t at : repointed.failed)
        unchanged(int(document.left(qsizetype(spans[at].start)).count(u'\n')) + 1);
    std::sort(plan.unchanged.begin(), plan.unchanged.end());

    const auto isPacked = [&](const QString &path) {
        const QString name = QDir::isAbsolutePath(path) ? QString() : nameInPack(baseDirectory + u'/' + path);
        if (!name.isEmpty())
            use(name, false);
        return !name.isEmpty();
    };
    findLinks(plan.text, blocks, assets, isPacked, plan);
    if (source) {
        plan.fromPack = true;
        plan.otherEntries = source->keptEntries();
        for (const QString &name : std::as_const(unused))
            (isPicture(assetsOfPack + u'/' + name) ? plan.unusedPictures : plan.unusedFiles).append(name);
    }
    mapItems(document, plan.text, plan);
    return plan;
}

QString question(const Plan &plan)
{
    // By folder, in the order of their names.
    std::map<QString, QStringList> outside;
    qsizetype outsideCount = 0;
    for (const Plan::Picture &picture : plan.pictures) {
        if (!picture.outside)
            continue;
        const QFileInfo info(picture.file);
        outside[QDir::toNativeSeparators(info.path())].append(info.fileName());
        ++outsideCount;
    }
    if (outside.empty() && plan.missing.isEmpty() && plan.unchanged.isEmpty() && plan.fullPaths.isEmpty()
        && plan.unusedPictures.isEmpty() && plan.unusedFiles.isEmpty() && plan.otherEntries == 0)
        return {};
    QStringList parts;
    const qsizetype insideCount = plan.pictures.size() - outsideCount;
    if (insideCount > 0) {
        if (plan.fromPack)
            parts.append(insideCount == 1 ? Tr::tr("1 picture from the pack goes in.")
                                          : Tr::tr("%1 pictures from the pack go in.").arg(insideCount));
        else
            parts.append(insideCount == 1 ? Tr::tr("1 picture from the document's folder goes in.")
                                          : Tr::tr("%1 pictures from the document's folder go in.").arg(insideCount));
    }
    if (!plan.files.isEmpty()) {
        parts.append(plan.files.size() == 1 ? Tr::tr("1 other file from the pack that the text names goes in.")
                                            : Tr::tr("%1 other files from the pack that the text names go in.").arg(plan.files.size()));
    }
    if (outsideCount > 0) {
        QString part = plan.fromPack
                           ? (outsideCount == 1 ? Tr::tr("1 picture from outside the pack goes in too:")
                                                : Tr::tr("%1 pictures from outside the pack go in too:").arg(outsideCount))
                       : outsideCount == 1
                           ? Tr::tr("1 picture from outside the document's folder goes in too:")
                           : Tr::tr("%1 pictures from outside the document's folder go in too:").arg(outsideCount);
        int folders = 0;
        qsizetype more = 0;
        for (const auto &[folder, names] : outside) {
            if (++folders > 5) {
                more += names.size();
                continue;
            }
            part += u'\n' + Tr::tr("From %1: %2").arg(folder, namesIn(names, QStringLiteral(", "), 4));
        }
        if (more > 0)
            part += u'\n' + Tr::tr("From other folders: %1 more").arg(more);
        parts.append(part);
    }
    if (!plan.unusedPictures.isEmpty()) {
        parts.append((plan.unusedPictures.size() == 1
                          ? Tr::tr("1 picture in the pack that the text no longer shows stays out:")
                          : Tr::tr("%1 pictures in the pack that the text no longer shows stay out:")
                                .arg(plan.unusedPictures.size()))
                     + u'\n' + namesIn(plan.unusedPictures, QStringLiteral(", "), 5));
    }
    if (!plan.unusedFiles.isEmpty()) {
        parts.append((plan.unusedFiles.size() == 1
                          ? Tr::tr("1 other file in the pack that the text does not name stays out:")
                          : Tr::tr("%1 other files in the pack that the text does not name stay out:")
                                .arg(plan.unusedFiles.size()))
                     + u'\n' + namesIn(plan.unusedFiles, QStringLiteral(", "), 5));
    }
    if (plan.otherEntries > 0) {
        // (Folders are counted too, and names that were not safe to unpack.)
        parts.append(plan.otherEntries == 1
                         ? Tr::tr("1 item in the pack that this app does not use stays out.")
                         : Tr::tr("%1 items in the pack that this app does not use stay out.").arg(plan.otherEntries));
    }
    if (!plan.missing.isEmpty()) {
        parts.append((plan.missing.size() == 1
                          ? Tr::tr("1 picture stays out, as it is missing or cannot be read:")
                          : Tr::tr("%1 pictures stay out, as they are missing or cannot be read:").arg(plan.missing.size()))
                     + u'\n' + namesIn(plan.missing, QStringLiteral("\n"), 5));
    }
    if (!plan.unchanged.isEmpty()) {
        QStringList lines;
        for (const int line : plan.unchanged)
            lines.append(QString::number(line));
        parts.append(Tr::tr("The addresses of pictures at these lines cannot be read and stay as they are written: %1")
                         .arg(namesIn(lines, QStringLiteral(", "), 10)));
    }
    if (!plan.fullPaths.isEmpty()) {
        parts.append((plan.fullPaths.size() == 1
                          ? Tr::tr("1 link in the text names a folder of this computer, and stays as it is:")
                          : Tr::tr("%1 links in the text name folders of this computer, and stay as they are:")
                                .arg(plan.fullPaths.size()))
                     + u'\n' + namesIn(plan.fullPaths, QStringLiteral("\n"), 5));
    }
    parts.append(Tr::tr("Whoever gets the file can see all that is in it."));
    return parts.join(QStringLiteral("\n\n"));
}

QString report(const Plan &plan)
{
    QStringList parts;
    if (!plan.missing.isEmpty())
        parts.append(Tr::tr("These pictures are not in it:") + u'\n'
                     + namesIn(plan.missing, QStringLiteral("\n"), 10));
    if (!plan.links.isEmpty())
        parts.append(Tr::tr("The text links to these files on this computer. They are not in it:") + u'\n'
                     + namesIn(plan.links, QStringLiteral("\n"), 10));
    return parts.join(QStringLiteral("\n\n"));
}

bool run(const Job &job, QString *error)
{
    const std::shared_ptr<Pack> pack = Pack::create(QFileInfo(job.target).completeBaseName(), error);
    if (!pack)
        return false;
    const QString assets = pack->bundle() + QStringLiteral("/assets");
    for (const Plan::Picture &picture : job.plan.pictures + job.plan.files) {
        // (One from a pack may be in a folder there.)
        const QString folder = QFileInfo(assets + u'/' + picture.name).path();
        if (!QDir().mkpath(folder)) {
            if (error)
                *error = Tr::tr("The folder %1 could not be made.").arg(QDir::toNativeSeparators(folder));
            return false;
        }
        QFile from;
        QString reason;
        bool copied = openRegularFile(from, picture.file, &reason);
        if (copied) {
            QFile to(assets + u'/' + picture.name);
            copied = to.open(QIODevice::WriteOnly | QIODevice::NewOnly);
            while (copied && !from.atEnd()) {
                const QByteArray part = from.read(4 * 1024 * 1024);
                copied = from.error() == QFileDevice::NoError && to.write(part) == part.size();
            }
            copied = copied && to.flush();
            if (!copied)
                reason = from.error() != QFileDevice::NoError ? from.errorString() : to.errorString();
        }
        if (!copied) {
            if (error)
                *error = QDir::toNativeSeparators(picture.file) + u'\n' + reason;
            return false;
        }
    }
    for (const auto &[name, json] : job.layouts)
        layouts::writeNew(pack->bundle(), Part::Reading, name, withFigures(json, job.plan).toObject());

    if (!job.documentPath.isEmpty()) {
        const print::PrintRecords records(job.documentPath, job.layoutFolder);
        const print::PrintRecords packed(QString(), pack->bundle());
        for (const print::PrintRecord &record : records.list()) {
            if (record.old) {
                print::PrintSettings settings = record.settings;
                settings.items = withItems({{QStringLiteral("settings"), settings.toJson()}}, job.plan)
                                     .value(QStringLiteral("settings"))
                                     .toObject()
                                     .value(QStringLiteral("items"))
                                     .toArray();
                packed.add(settings, record.lastPrinted);
            } else if (const auto json = layouts::read(job.layoutFolder, Part::Printing, record.file,
                                                       QLatin1String(print::PrintRecords::formatName))) {
                layouts::writeNew(pack->bundle(), Part::Printing, QFileInfo(record.file).completeBaseName(),
                                  withItems(*json, job.plan));
            }
        }
    }

    QString text = job.plan.text;
    if (job.crlf)
        text.replace(u'\n', QStringLiteral("\r\n"));
    const std::optional<QByteArray> bytes = pack->build(text.toUtf8(), job.plan.text, error);
    if (!bytes)
        return false;
    print::ReplacingFile file(job.target);
    if (!file.open(error))
        return false;
    if (file.device()->write(*bytes) != bytes->size()) {
        if (error)
            *error = file.device()->errorString();
        return false;
    }
    return file.commit(error);
}

} // namespace vn::pack
