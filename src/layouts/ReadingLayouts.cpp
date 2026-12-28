#include "layouts/ReadingLayouts.h"

#include "layouts/LayoutFolder.h"
#include "layouts/PrintRecords.h"

#include <QJsonArray>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QTimeZone>

#include <algorithm>
#include <utility>

namespace vn {

using layouts::Part;

namespace {

QList<ReadingLayouts *> &live()
{
    static QList<ReadingLayouts *> all;
    return all;
}

QDate &testDay()
{
    static QDate day;
    return day;
}

QDateTime now()
{
    return testDay().isValid() ? QDateTime(testDay(), QTime(12, 0), QTimeZone::UTC) : QDateTime::currentDateTimeUtc();
}

// The keys this version writes; any other in a file is kept.
const QStringList &knownKeys()
{
    static const QStringList keys{QStringLiteral("format"),  QStringLiteral("version"),
                                  QStringLiteral("name"),    QStringLiteral("columns"),
                                  QStringLiteral("changed"), QStringLiteral("charactersPerColumn"),
                                  QStringLiteral("pictures"), QStringLiteral("pictureGroups")};
    return keys;
}

// The name of a view's file, for a person looking into the folder.
QString fileNameFor(const LayoutView &view)
{
    return !view.name.isEmpty() ? view.name
           : view.columns == 0  ? QStringLiteral("scroll")
           : view.columns == 1  ? QStringLiteral("1 column")
                                : QStringLiteral("%1 columns").arg(view.columns);
}

constexpr int mostColumns = 99;
constexpr qreal leastScale = 0.05;
constexpr qreal mostScale = 20;

// A picture by its address, as an entry of the file has it. (An address is
// made an id again, not trusted to be one: a file from elsewhere may have
// any.) Empty if there is none.
QString pictureOf(const QJsonObject &entry)
{
    const QString address = entry.value(QStringLiteral("address")).toString();
    const QString hash = entry.value(QStringLiteral("addressHash")).toString();
    return !address.isEmpty() && address.size() <= 10000 ? figures::pictureId(address)
           : !hash.isEmpty() && hash.size() <= 64        ? QStringLiteral("p#") + hash
                                                         : QString();
}

} // namespace

struct ReadingLayouts::Layout
{
    LayoutView view; // (A named one's columns are what it was saved with.)
    int chars = 0;
    QDateTime changed;
    FigureScales scales;
    // Since when a picture of a size is gone from the document.
    QHash<std::pair<QString, int>, QDate> gone;
    // How groups of pictures are shown, by their first picture; and since
    // when that is gone.
    GroupChoices groups;
    QHash<std::pair<QString, int>, QDate> groupsGone;
    QJsonObject other; // What the file has that is not known here.
    // Entries of "pictures" that are not understood.
    QJsonArray otherPictures;
    QJsonArray otherGroups;

    // Its file, as last read or written; no name: none yet.
    layouts::Entry file;
    QJsonObject inFile;
    QDateTime looked; // When that was.
    quint64 edits = 0; // Goes up with each change here...
    quint64 saved = 0; // ... and what of them is in the file.
    bool isDirty() const { return edits != saved; }
    // Put back to the defaults: what the file has that is not known here goes too.
    bool forgotten = false;

    // Whether the file may be another now. Its time says so, but not of two
    // writes in one tick of the file system's clock (two seconds on FAT):
    // a file that new when it was read may have been written again since.
    bool mayDiffer(const layouts::Entry &now) const
    {
        return file != now || !looked.isValid() || file.modified.msecsTo(looked) < 2000;
    }
};

// What the helper thread does: values and files only.
struct ReadingLayouts::Job
{
    struct Item
    {
        LayoutView view;
        quint64 edits = 0;
        QJsonObject json;
        QString file;       // Its file, if it has one.
        QString name;       // What its file should be called.
        bool forgotten = false;
        layouts::Entry written;
        QDateTime looked;
        QString error;
    };
    quint64 id = 0;
    QString folder;
    QString copyPrintsFrom;
    QStringList remove;
    std::vector<Item> items;
    QThread *thread = nullptr;

    ~Job()
    {
        if (thread) {
            thread->wait();
            delete thread;
        }
    }
};

ReadingLayouts::ReadingLayouts(QObject *parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);
    m_timer->setInterval(saveDelayMs);
    connect(m_timer, &QTimer::timeout, this, &ReadingLayouts::startJob);
    live().append(this);
}

ReadingLayouts::~ReadingLayouts()
{
    live().removeAll(this);
    const QSignalBlocker quiet(this); // (Whoever listened may be going too.)
    m_counts = nullptr;
    flush();
}

void ReadingLayouts::setFolder(const QString &folder)
{
    if (m_folder == folder)
        return;
    flush();
    m_folder = folder;
    m_layouts.clear();
    m_forgottenFiles.clear();
    m_copyPrintsFrom.clear();
    m_read = m_folder.isEmpty();
    m_toldFailure = false;
    ++m_serial;
    Q_EMIT changed();
}

void ReadingLayouts::moveTo(const QString &folder)
{
    if (m_folder == folder)
        return;
    ensureRead();
    flush(); // (To where they were.)
    const QString old = std::exchange(m_folder, folder);
    m_forgottenFiles.clear();
    m_toldFailure = false;
    m_copyPrintsFrom = old;
    // The other name's own, if it has any.
    std::vector<std::unique_ptr<Layout>> mine = std::exchange(m_layouts, {});
    m_read = m_folder.isEmpty();
    ensureRead();
    if (m_layouts.empty()) {
        m_layouts = std::move(mine);
        for (const auto &layout : m_layouts) {
            layout->file = {};
            ++layout->edits;
        }
    }
    ++m_serial;
    if (!m_layouts.empty() || !m_copyPrintsFrom.isEmpty())
        m_timer->start();
    Q_EMIT changed();
}

void ReadingLayouts::ensureRead() const
{
    if (m_read)
        return;
    m_read = true;
    const_cast<ReadingLayouts *>(this)->refresh();
}

void ReadingLayouts::refresh()
{
    if (m_folder.isEmpty() || !m_read || m_job)
        return; // (Not read yet: it will be. Being written: once it is.)
    const QList<layouts::Entry> files = layouts::entries(m_folder, Part::Reading);
    bool different = false;
    // Gone from the folder, and not changed here: gone.
    different = std::erase_if(m_layouts, [&](const std::unique_ptr<Layout> &layout) {
                    return !layout->isDirty() && !layout->file.name.isEmpty()
                           && std::none_of(files.cbegin(), files.cend(), [&](const layouts::Entry &file) {
                                  return file.name == layout->file.name;
                              });
                }) > 0;
    // Of a folder made to be slow, only the newest are read.
    QSet<QString> unread;
    QList<layouts::Entry> newest = files;
    std::stable_sort(newest.begin(), newest.end(),
                     [](const layouts::Entry &a, const layouts::Entry &b) { return a.modified > b.modified; });
    qint64 budget = 2 * layouts::mostBytes;
    for (const layouts::Entry &file : std::as_const(newest)) {
        if ((budget -= file.size) < 0)
            unread.insert(file.name);
    }
    for (const layouts::Entry &file : files) {
        const auto known = std::find_if(m_layouts.begin(), m_layouts.end(),
                                        [&](const auto &layout) { return layout->file.name == file.name; });
        if (known != m_layouts.end() && ((*known)->isDirty() || !(*known)->mayDiffer(file)))
            continue;
        if (m_forgottenFiles.contains(file.name))
            continue; // (About to be taken away.)
        std::unique_ptr<Layout> layout;
        const QDateTime looked = QDateTime::currentDateTimeUtc();
        if (!unread.contains(file.name)) {
            if (const auto json = layouts::read(m_folder, Part::Reading, file.name, QLatin1String(formatName))) {
                if (known != m_layouts.end() && (*known)->inFile == *json) {
                    (*known)->file = file;
                    (*known)->looked = looked;
                    continue;
                }
                layout = fromJson(*json);
                if (layout)
                    layout->inFile = *json;
            }
        }
        if (known != m_layouts.end()) {
            m_layouts.erase(known);
            different = true;
        }
        if (!layout)
            continue;
        layout->file = file;
        layout->looked = looked;
        // Two files of one view (one was broken when the other was made):
        // the one changed last. What was changed here stays.
        const auto same = std::find_if(m_layouts.begin(), m_layouts.end(), [&](const auto &other) {
            return layout->view.name.isEmpty() ? other->view == layout->view
                                               : other->view.name.compare(layout->view.name, Qt::CaseInsensitive) == 0;
        });
        if (same != m_layouts.end()) {
            if ((*same)->isDirty() || (*same)->changed >= layout->changed)
                continue;
            m_layouts.erase(same);
        }
        m_layouts.push_back(std::move(layout));
        different = true;
    }
    if (different) {
        ++m_serial;
        Q_EMIT changed();
    }
}

ReadingLayouts::Layout *ReadingLayouts::find(const LayoutView &view) const
{
    ensureRead();
    for (const auto &layout : m_layouts) {
        // (A named layout is its name: its columns are what it holds.)
        if (view.name.isEmpty() ? layout->view == view
                                : layout->view.name.compare(view.name, Qt::CaseInsensitive) == 0)
            return layout.get();
    }
    return nullptr;
}

ReadingLayouts::Layout *ReadingLayouts::nearest(const LayoutView &view) const
{
    if (Layout *layout = find(view))
        return layout;
    // Fewer columns first (the nearest number), then more, then Scroll.
    Layout *fewer = nullptr;
    Layout *more = nullptr;
    Layout *scroll = nullptr;
    for (const auto &layout : m_layouts) {
        const int columns = layout->view.columns;
        if (!layout->view.name.isEmpty())
            continue;
        if (columns == 0)
            scroll = layout.get();
        else if (columns < view.columns)
            fewer = !fewer || columns > fewer->view.columns ? layout.get() : fewer;
        else
            more = !more || columns < more->view.columns ? layout.get() : more;
    }
    return fewer ? fewer : more ? more : scroll;
}

ReadingLayouts::Layout &ReadingLayouts::own(const LayoutView &view)
{
    if (Layout *layout = find(view))
        return *layout;
    auto layout = std::make_unique<Layout>();
    if (const Layout *from = nearest(view)) {
        layout->scales = from->scales;
        layout->gone = from->gone;
        layout->groups = from->groups;
        layout->groupsGone = from->groupsGone;
        layout->other = from->other;
        layout->otherPictures = from->otherPictures;
        layout->otherGroups = from->otherGroups;
    }
    layout->view = view;
    m_layouts.push_back(std::move(layout));
    return *m_layouts.back();
}

void ReadingLayouts::touch(Layout &layout)
{
    layout.changed = now();
    ++layout.edits;
    ++m_serial;
    // (Not started again by the next change: steady changes are saved too.)
    if (!m_folder.isEmpty() && !m_timer->isActive())
        m_timer->start();
    Q_EMIT changed();
}

FigureScales ReadingLayouts::figureScales(const LayoutView &view) const
{
    const Layout *layout = nearest(view);
    return layout ? layout->scales : FigureScales();
}

void ReadingLayouts::setFigureScale(const LayoutView &view, const QString &id, int nth, qreal scale)
{
    if (id.isEmpty() || nth < 1 || figureScales(view).value(id).value(nth, 1) == scale)
        return;
    Layout &layout = own(view);
    if (scale == 1) {
        QMap<int, qreal> &sizes = layout.scales[id];
        sizes.remove(nth);
        if (sizes.isEmpty())
            layout.scales.remove(id);
    } else {
        layout.scales[id].insert(nth, qBound(leastScale, scale, mostScale));
    }
    layout.gone.remove({id, nth});
    touch(layout);
}

GroupChoices ReadingLayouts::groupChoices(const LayoutView &view) const
{
    const Layout *layout = nearest(view);
    return layout ? layout->groups : GroupChoices();
}

void ReadingLayouts::setGroupChoice(const LayoutView &view, const QList<std::pair<QString, int>> &pictures,
                                    const GroupChoice &choice)
{
    const auto known = [](const std::pair<QString, int> &p) { return !p.first.isEmpty() && p.second > 0; };
    const auto first = std::find_if(pictures.cbegin(), pictures.cend(), known);
    if (first == pictures.cend())
        return;
    GroupChoices changed = groupChoices(view);
    for (const auto &[id, nth] : pictures) {
        if (const auto it = changed.find(id); it != changed.end()) {
            it->remove(nth);
            if (it->isEmpty())
                changed.erase(it);
        }
    }
    if (!choice.isDefault())
        changed[first->first].insert(first->second, choice);
    if (changed == groupChoices(view))
        return;
    Layout &layout = own(view);
    layout.groups = std::move(changed);
    for (const auto &picture : pictures)
        layout.groupsGone.remove(picture);
    touch(layout);
}

std::optional<ReadingLayouts::Info> ReadingLayouts::layout(const LayoutView &view) const
{
    const Layout *l = find(view);
    if (!l)
        return std::nullopt;
    return Info{l->view, l->changed, l->chars, l->scales.isEmpty() && l->groups.isEmpty() && l->other.isEmpty()};
}

QList<ReadingLayouts::Info> ReadingLayouts::layouts() const
{
    ensureRead();
    QList<Info> result;
    for (const auto &l : m_layouts)
        result.append(*layout(l->view));
    std::sort(result.begin(), result.end(), [](const Info &a, const Info &b) {
        if (a.view.name.isEmpty() != b.view.name.isEmpty())
            return a.view.name.isEmpty();
        return a.view.name.isEmpty() ? a.view.columns < b.view.columns
                                     : a.view.name.compare(b.view.name, Qt::CaseInsensitive) < 0;
    });
    return result;
}

std::optional<LayoutView> ReadingLayouts::shownIn(const LayoutView &view) const
{
    const Layout *layout = nearest(view);
    return layout ? std::optional<LayoutView>(layout->view) : std::nullopt;
}

bool ReadingLayouts::hasName(const QString &name) const
{
    return !name.isEmpty() && find({0, name});
}

bool ReadingLayouts::saveAs(const QString &name, const LayoutView &from, int columns, int chars)
{
    const QString clean = layouts::cleanName(name);
    if (clean.isEmpty() || hasName(clean))
        return false;
    auto layout = std::make_unique<Layout>();
    if (const Layout *shown = nearest(from))
        *layout = *shown;
    layout->file = {};
    layout->saved = layout->edits;
    layout->view = {qBound(0, columns, mostColumns), clean};
    layout->chars = chars;
    m_layouts.push_back(std::move(layout));
    touch(*m_layouts.back());
    return true;
}

bool ReadingLayouts::rename(const QString &from, const QString &to)
{
    const QString clean = layouts::cleanName(to);
    Layout *layout = from.isEmpty() ? nullptr : find({0, from});
    const Layout *taken = clean.isEmpty() ? nullptr : find({0, clean});
    if (!layout || clean.isEmpty() || (taken && taken != layout))
        return false;
    const QString old = std::exchange(layout->view.name, clean);
    if (old == clean)
        return true;
    Q_EMIT renamed(old, clean); // (First: the tabs that show it follow.)
    touch(*layout);
    return true;
}

void ReadingLayouts::setChars(const QString &name, int chars)
{
    Layout *layout = name.isEmpty() ? nullptr : find({0, name});
    if (!layout || layout->chars == chars)
        return;
    layout->chars = chars;
    touch(*layout);
}

bool ReadingLayouts::removeNamed(const QString &name, QString *error)
{
    if (name.isEmpty())
        return false;
    if (m_job)
        finishJob(); // (Its file is the one being written, maybe.)
    const Layout *layout = find({0, name});
    if (!layout)
        return true;
    const QString file = layout->file.name;
    if (!file.isEmpty() && !layouts::isGone(m_folder, Part::Reading, file)) {
        const auto json = layouts::read(m_folder, Part::Reading, file, QLatin1String(formatName));
        if (!json) {
            if (error)
                *error = tr("Its file cannot be read now, and was left as it is.");
            return false;
        }
        // (Renamed here and not written yet, it has the old name. With yet
        // another, it holds another layout now, and this one is gone.)
        const std::unique_ptr<Layout> there = fromJson(*json);
        const std::unique_ptr<Layout> before = fromJson(layout->inFile);
        const auto isNamed = [&](const QString &other) {
            return there && there->view.name.compare(other, Qt::CaseInsensitive) == 0;
        };
        if ((isNamed(name) || (before && isNamed(before->view.name)))
            && !layouts::remove(m_folder, Part::Reading, file, error))
            return false;
    }
    std::erase_if(m_layouts, [&](const auto &other) { return other.get() == layout; });
    ++m_serial;
    Q_EMIT removed(name);
    Q_EMIT changed();
    refresh();
    return true;
}

void ReadingLayouts::forget(const LayoutView &view)
{
    Layout *layout = find(view);
    // Without a layout of its own the view would show the nearest one's
    // again, not the defaults: with others there, one at the defaults stays.
    const bool others = std::any_of(m_layouts.cbegin(), m_layouts.cend(), [&](const auto &other) {
        return other.get() != layout && other->view.name.isEmpty();
    });
    if (!layout && !others)
        return;
    if (view.name.isEmpty() && !others) {
        if (!layout->file.name.isEmpty())
            m_forgottenFiles.append(layout->file.name);
        std::erase_if(m_layouts, [&](const auto &other) { return other.get() == layout; });
        ++m_serial;
        if (!m_folder.isEmpty() && !m_timer->isActive())
            m_timer->start();
        Q_EMIT changed();
        return;
    }
    Layout &mine = own(view);
    mine.scales.clear();
    mine.gone.clear();
    mine.groups.clear();
    mine.groupsGone.clear();
    mine.other = {};
    mine.otherPictures = {};
    mine.otherGroups = {};
    mine.forgotten = true;
    touch(mine);
}

// ---------------------------------------------------------------------------
// Files

std::unique_ptr<ReadingLayouts::Layout> ReadingLayouts::fromJson(const QJsonObject &json)
{
    auto layout = std::make_unique<Layout>();
    const QJsonValue columns = json.value(QStringLiteral("columns"));
    const int count = columns.toInt(-1);
    // (Without the number of columns it is not known which view it is of.)
    if (count < 0 || count > mostColumns)
        return nullptr;
    layout->view.columns = count;
    if (const QJsonValue name = json.value(QStringLiteral("name")); !name.isUndefined()) {
        layout->view.name = layouts::cleanName(name.toString());
        if (layout->view.name.isEmpty())
            return nullptr;
        layout->chars = qBound(0, json.value(QStringLiteral("charactersPerColumn")).toInt(), 1000);
    }
    layout->changed = layouts::timeFrom(json.value(QStringLiteral("changed")));
    const QJsonArray pictures = json.value(QStringLiteral("pictures")).toArray();
    int read = 0;
    for (const QJsonValue &value : pictures) {
        if (++read > mostFigures)
            break;
        const QJsonObject picture = value.toObject();
        const QString diagram = picture.value(QStringLiteral("diagram")).toString();
        QString id = pictureOf(picture);
        if (id.isEmpty() && !diagram.isEmpty() && diagram.size() <= 64)
            id = QStringLiteral("d:") + diagram;
        const int nth = picture.value(QStringLiteral("which")).toInt(1);
        const double size = picture.value(QStringLiteral("size")).toDouble(0);
        if (id.isEmpty() || nth < 1 || !(size > 0)) {
            layout->otherPictures.append(value);
            continue;
        }
        layout->scales[id].insert(nth, qBound(leastScale, size, mostScale));
        if (const QDate gone = QDate::fromString(picture.value(QStringLiteral("goneSince")).toString(), Qt::ISODate); gone.isValid())
            layout->gone.insert({id, nth}, gone);
    }
    read = 0;
    const QJsonArray groups = json.value(QStringLiteral("pictureGroups")).toArray();
    for (const QJsonValue &value : groups) {
        if (++read > mostFigures)
            break;
        const QJsonObject group = value.toObject();
        const QString id = pictureOf(group);
        const int nth = group.value(QStringLiteral("which")).toInt(1);
        const QString show = group.value(QStringLiteral("show")).toString();
        GroupChoice choice;
        choice.together = togetherFrom(show);
        if (const double size = group.value(QStringLiteral("size")).toDouble(1); size > 0)
            choice.size = qBound(leastScale, size, mostScale);
        choice.large = qBound(1, group.value(QStringLiteral("large")).toInt(1), figures::mostTogether);
        // (One shown in a way this version does not know stays in the file.)
        if (id.isEmpty() || nth < 1 || choice.isDefault() || (!show.isEmpty() && !choice.together)) {
            layout->otherGroups.append(value);
            continue;
        }
        layout->groups[id].insert(nth, choice);
        if (const QDate gone = QDate::fromString(group.value(QStringLiteral("goneSince")).toString(), Qt::ISODate); gone.isValid())
            layout->groupsGone.insert({id, nth}, gone);
    }
    layout->other = json;
    for (const QString &key : knownKeys())
        layout->other.remove(key);
    return layout;
}

QJsonObject ReadingLayouts::toJson(const Layout &layout)
{
    QJsonObject json = layout.other;
    json.insert(QStringLiteral("format"), QLatin1String(formatName));
    json.insert(QStringLiteral("version"), version);
    json.insert(QStringLiteral("columns"), layout.view.columns);
    json.insert(QStringLiteral("changed"), layouts::timeText(layout.changed));
    if (!layout.view.name.isEmpty()) {
        json.insert(QStringLiteral("name"), layout.view.name);
        json.insert(QStringLiteral("charactersPerColumn"), layout.chars);
    }
    QStringList ids = layout.scales.keys();
    ids.sort(); // (The same sizes give the same file.)
    QJsonArray pictures;
    for (const QString &id : std::as_const(ids)) {
        const QMap<int, qreal> sizes = layout.scales.value(id);
        for (auto it = sizes.cbegin(); it != sizes.cend(); ++it) {
            const QLatin1String key(id.startsWith(QLatin1String("p:"))   ? "address"
                                    : id.startsWith(QLatin1String("p#")) ? "addressHash"
                                                                         : "diagram");
            QJsonObject picture{{key, id.mid(2)}, {QStringLiteral("size"), qRound(it.value() * 1000) / 1000.0}};
            if (it.key() > 1)
                picture.insert(QStringLiteral("which"), it.key());
            if (const auto gone = layout.gone.constFind({id, it.key()}); gone != layout.gone.cend())
                picture.insert(QStringLiteral("goneSince"), gone->toString(Qt::ISODate));
            pictures.append(picture);
        }
    }
    for (const QJsonValue &value : layout.otherPictures)
        pictures.append(value);
    json.insert(QStringLiteral("pictures"), pictures);
    QJsonArray groups;
    ids = layout.groups.keys();
    ids.sort();
    for (const QString &id : std::as_const(ids)) {
        const QMap<int, GroupChoice> choices = layout.groups.value(id);
        for (auto it = choices.cbegin(); it != choices.cend(); ++it) {
            QJsonObject group{{QLatin1String(id.startsWith(QLatin1String("p#")) ? "addressHash" : "address"), id.mid(2)}};
            if (it.key() > 1)
                group.insert(QStringLiteral("which"), it.key());
            if (it->together)
                group.insert(QStringLiteral("show"), togetherName(*it->together));
            if (it->size != 1)
                group.insert(QStringLiteral("size"), qRound(it->size * 1000) / 1000.0);
            if (it->large != 1)
                group.insert(QStringLiteral("large"), it->large);
            if (const auto gone = layout.groupsGone.constFind({id, it.key()}); gone != layout.groupsGone.cend())
                group.insert(QStringLiteral("goneSince"), gone->toString(Qt::ISODate));
            groups.append(group);
        }
    }
    for (const QJsonValue &value : layout.otherGroups)
        groups.append(value);
    // (None: as a file from before there were any.)
    if (!groups.isEmpty())
        json.insert(QStringLiteral("pictureGroups"), groups);
    return json;
}

QList<std::pair<QString, QJsonObject>> ReadingLayouts::exported() const
{
    ensureRead();
    QList<std::pair<QString, QJsonObject>> files;
    for (const auto &layout : m_layouts)
        files.append({fileNameFor(layout->view), toJson(*layout)});
    return files;
}

// Of what is kept by pictures (their sizes, the choices for groups), notes
// what is of pictures that are gone, and drops the oldest of that.
template<typename Value>
static void dropGoneOf(QHash<QString, QMap<int, Value>> &kept, QHash<std::pair<QString, int>, QDate> &since,
                       const std::optional<FigureIndex> &index, const QDate &today)
{
    struct Gone
    {
        QDate since;
        QString id;
        int nth;
    };
    QList<Gone> gone;
    qsizetype all = 0;
    for (auto it = kept.cbegin(); it != kept.cend(); ++it) {
        for (auto one = it->cbegin(); one != it->cend(); ++one) {
            ++all;
            const std::pair key(it.key(), one.key());
            if (index) {
                if (one.key() <= index->count(it.key()))
                    since.remove(key);
                else if (!since.contains(key))
                    since.insert(key, today);
            }
            if (const auto day = since.constFind(key); day != since.cend())
                gone.append({*day, it.key(), one.key()});
        }
    }
    // The longest gone first: over goneDays, over mostGone, or over what a
    // layout may hold.
    std::sort(gone.begin(), gone.end(), [](const Gone &a, const Gone &b) { return a.since < b.since; });
    qsizetype left = gone.size();
    for (const Gone &g : std::as_const(gone)) {
        if (g.since.daysTo(today) <= ReadingLayouts::goneDays && left <= ReadingLayouts::mostGone
            && all <= ReadingLayouts::mostFigures)
            break;
        since.remove({g.id, g.nth});
        QMap<int, Value> &those = kept[g.id];
        those.remove(g.nth);
        if (those.isEmpty())
            kept.remove(g.id);
        --left;
        --all;
    }
}

void ReadingLayouts::dropGone(Layout &layout, const std::optional<FigureIndex> &index) const
{
    const QDate today = now().date();
    dropGoneOf(layout.scales, layout.gone, index, today);
    dropGoneOf(layout.groups, layout.groupsGone, index, today);
}

bool ReadingLayouts::isSaved() const
{
    return !m_job && m_forgottenFiles.isEmpty() && m_copyPrintsFrom.isEmpty()
           && std::none_of(m_layouts.cbegin(), m_layouts.cend(), [](const auto &layout) { return layout->isDirty(); });
}

void ReadingLayouts::startJob()
{
    if (m_folder.isEmpty() || isSaved())
        return;
    if (m_job)
        return; // (Once it is done: see finishJob.)
    auto job = std::make_unique<Job>();
    job->id = ++m_lastJob;
    job->folder = m_folder;
    job->copyPrintsFrom = std::exchange(m_copyPrintsFrom, {});
    job->remove = std::exchange(m_forgottenFiles, {});
    std::optional<std::optional<FigureIndex>> index; // (Counted once, if at all.)
    for (const auto &layout : m_layouts) {
        if (!layout->isDirty())
            continue;
        if (!index)
            index = m_counts ? m_counts() : std::nullopt;
        dropGone(*layout, *index);
        Job::Item item;
        item.view = layout->view;
        item.edits = layout->edits;
        item.json = toJson(*layout);
        item.forgotten = std::exchange(layout->forgotten, false);
        item.file = layout->file.name;
        item.name = fileNameFor(layout->view);
        job->items.push_back(std::move(item));
    }
    Job *raw = job.get();
    job->thread = QThread::create([raw] { run(*raw); });
    connect(
        job->thread, &QThread::finished, this,
        [this, id = job->id] {
            if (m_job && m_job->id == id)
                finishJob();
        },
        Qt::QueuedConnection);
    m_job = std::move(job);
    m_job->thread->start();
}

// On the helper thread.
void ReadingLayouts::run(Job &job)
{
    if (!job.copyPrintsFrom.isEmpty())
        print::PrintRecords::copyAll(job.copyPrintsFrom, job.folder);
    for (const QString &file : std::as_const(job.remove)) {
        // (Only what is still one of ours.)
        if (layouts::read(job.folder, Part::Reading, file, QLatin1String(formatName)))
            layouts::remove(job.folder, Part::Reading, file);
    }
    for (Job::Item &item : job.items) {
        const auto isSameView = [&](const QJsonObject &json) {
            const std::unique_ptr<Layout> layout = fromJson(json);
            return layout
                   && (item.view.name.isEmpty() ? layout->view == item.view
                                                : layout->view.name.compare(item.view.name, Qt::CaseInsensitive) == 0);
        };
        QString file = item.file;
        std::optional<QJsonObject> there;
        if (!file.isEmpty()) {
            there = layouts::read(job.folder, Part::Reading, file, QLatin1String(formatName));
            // Not readable now, though it is there: someone's, left as it is.
            if (!there && layouts::isTaken(job.folder, Part::Reading, file))
                file.clear();
        } else {
            // Another window of another copy of the app may have made one.
            const QList<layouts::Entry> files = layouts::entries(job.folder, Part::Reading);
            for (const layouts::Entry &entry : files) {
                there = layouts::read(job.folder, Part::Reading, entry.name, QLatin1String(formatName));
                if (there && isSameView(*there)) {
                    file = entry.name;
                    break;
                }
                there.reset();
            }
        }
        QJsonObject json = item.json;
        if (there && !item.forgotten) {
            // What is not known here, as the file has it now; the rest is ours.
            QJsonObject merged = *there;
            for (const QString &key : knownKeys())
                merged.remove(key);
            for (const QString &key : knownKeys()) {
                if (json.contains(key))
                    merged.insert(key, json.value(key));
            }
            json = merged;
        }
        if (there) // (A newer version's file stays one: what it added is still in it.)
            json.insert(QStringLiteral("version"), qMax(version, there->value(QStringLiteral("version")).toInt()));
        if (file.isEmpty()) {
            file = layouts::writeNew(job.folder, Part::Reading, item.name, json, &item.error);
        } else if (!layouts::write(job.folder, Part::Reading, file, json, &item.error)) {
            file.clear();
        } else if (!item.view.name.isEmpty()) {
            file = layouts::rename(job.folder, Part::Reading, file, item.name); // (Renamed, maybe.)
        }
        if (file.isEmpty())
            continue;
        item.error.clear();
        const QList<layouts::Entry> files = layouts::entries(job.folder, Part::Reading);
        const auto entry = std::find_if(files.cbegin(), files.cend(), [&](const auto &e) { return e.name == file; });
        item.json = json;
        item.looked = QDateTime::currentDateTimeUtc();
        item.written = entry != files.cend() ? *entry : layouts::Entry{file, {}, 0};
    }
}

void ReadingLayouts::finishJob()
{
    const std::unique_ptr<Job> job = std::move(m_job);
    job->thread->wait();
    QString error;
    for (const Job::Item &item : job->items) {
        const auto it = std::find_if(m_layouts.begin(), m_layouts.end(), [&](const auto &layout) {
            return layout->view == item.view
                   || (!item.file.isEmpty() && layout->file.name == item.file); // (Renamed meanwhile.)
        });
        if (item.written.name.isEmpty()) {
            error = item.error;
        } else if (it == m_layouts.end()) {
            m_forgottenFiles.append(item.written.name); // (Forgotten meanwhile.)
        } else {
            (*it)->file = item.written;
            (*it)->inFile = item.json;
            (*it)->looked = item.looked;
            (*it)->saved = item.edits;
        }
    }
    if (!error.isEmpty()) {
        // They stay in memory, and the next change tries again.
        if (!std::exchange(m_toldFailure, true))
            Q_EMIT couldNotSave(error);
        return;
    }
    if (!isSaved() && !m_folder.isEmpty())
        m_timer->start();
}

bool ReadingLayouts::flush()
{
    m_timer->stop();
    if (m_job)
        finishJob();
    m_timer->stop();
    startJob();
    if (m_job)
        finishJob();
    m_timer->stop();
    return isSaved();
}

void ReadingLayouts::flushAll()
{
    const QList<ReadingLayouts *> all = live();
    for (ReadingLayouts *layouts : all)
        layouts->flush();
}

void ReadingLayouts::refreshAll()
{
    const QList<ReadingLayouts *> all = live();
    for (ReadingLayouts *layouts : all)
        layouts->refresh();
}

void ReadingLayouts::setTodayForTests(const QDate &day)
{
    testDay() = day;
}

} // namespace vn
