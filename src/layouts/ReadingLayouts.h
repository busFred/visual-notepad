// How the user likes to read one document: a layout for each view of it
// (Scroll, one column, two columns, ...) and any they gave a name, each with
// the sizes of the pictures. Shared by every tab of the document (TextFile
// owns it) and kept in its layout folder (LayoutFolder.h), a file a layout.
//
// A view without a layout of its own shows the nearest one's sizes: that of
// fewer columns first, then of more, then Scroll's. Changing something in it
// makes its own, starting from that.
//
// Changes are written by a helper thread a moment later, and by flush() at
// once. Only the layouts changed here are written; what another program
// wrote meanwhile in the others is read again (refresh), and what this
// version does not know in a file stays in it.
#pragma once

#include "markdown/FigureIndex.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QTimer;

namespace vn {

// Which layout: a number of columns (0: Scroll), or the name the user gave.
struct LayoutView
{
    int columns = 0;
    QString name;
    bool operator==(const LayoutView &) const = default;
};

class ReadingLayouts : public QObject
{
    Q_OBJECT

public:
    // Without a folder the layouts are in memory only.
    explicit ReadingLayouts(QObject *parent = nullptr);
    ~ReadingLayouts() override; // Writes what is still to be written.

    // The layout folder (layouts::folderFor). setFolder is for another
    // document: its layouts, read when they are first asked for. moveTo is
    // for this document under another name (Save As, the first save): the
    // layouts, and the records of its prints, go along unless that name has
    // its own.
    void setFolder(const QString &folder);
    void moveTo(const QString &folder);
    QString folder() const { return m_folder; }

    // What the view shows: its layout's sizes, else the nearest one's.
    FigureScales figureScales(const LayoutView &view) const;
    // Makes one figure larger or smaller in the view (1: as it fits).
    void setFigureScale(const LayoutView &view, const QString &id, int nth, qreal scale);
    // How groups of pictures are shown in the view (figures::pictureGroups),
    // and a choice for the group of `pictures` (their ids, and which of that
    // id each is). It is kept by the first of them that has an id; whatever
    // was kept by any of the others goes, as the group is one.
    GroupChoices groupChoices(const LayoutView &view) const;
    void setGroupChoice(const LayoutView &view, const QList<std::pair<QString, int>> &pictures, const GroupChoice &choice);
    // Goes up with every change of a layout.
    int serial() const { return m_serial; }

    struct Info
    {
        LayoutView view;
        QDateTime changed;
        int chars = 0;     // A named one's: characters per column, else 0.
        bool plain = true; // Everything in it is at its default.
    };
    // The layouts there are: Scroll, by columns, then the named ones by name.
    QList<Info> layouts() const;
    std::optional<Info> layout(const LayoutView &view) const; // Its own, if it has one.
    // The layout a view shows (itself if it has one); nullopt: the defaults.
    std::optional<LayoutView> shownIn(const LayoutView &view) const;

    // Keeps what `from` shows as a layout named `name` (layouts::cleanName),
    // with its number of columns and characters. False if there is one.
    bool saveAs(const QString &name, const LayoutView &from, int columns, int chars);
    bool rename(const QString &from, const QString &to);
    bool hasName(const QString &name) const; // (In any case: names are for people.)
    void setChars(const QString &name, int chars);
    // Deletes a named layout and its file, at once. False, with the layout
    // still there and why in *error, if the file could not be taken away: it
    // would come back with the next look into the folder. (An older file with
    // the same name in it, if there is one, is the layout then: hasName.)
    bool removeNamed(const QString &name, QString *error = nullptr);
    // Puts the view back to the defaults. (A named layout keeps its name,
    // columns and characters.)
    void forget(const LayoutView &view);

    // Reads again what changed in the folder.
    void refresh();
    // Writes what is still to be written, and waits for it. False if that failed.
    bool flush();
    bool isSaved() const;
    // What the files hold, or would (changes not written yet too), by their
    // names without ".json": for a copy of the document that is packed.
    QList<std::pair<QString, QJsonObject>> exported() const;
    // For every document: before the app ends; when a window is activated.
    static void flushAll();
    static void refreshAll();

    // How many figures of each id the document has now (nullopt: not known),
    // for telling which sizes are of pictures that are gone. Those are kept
    // for goneDays, and mostGone of them at most.
    void setFigureCounts(std::function<std::optional<FigureIndex>()> counts) { m_counts = std::move(counts); }
    static constexpr int goneDays = 30;
    static constexpr int mostGone = 200;
    static constexpr int mostFigures = 5000; // Sizes in a layout.
    static constexpr int saveDelayMs = 1000;
    // For tests: the day it is.
    static void setTodayForTests(const QDate &day);

    static constexpr char formatName[] = "visual-notepad-reading-layout";
    static constexpr int version = 1;

Q_SIGNALS:
    void changed();
    void renamed(const QString &from, const QString &to);
    void removed(const QString &name);
    // The first time only, for each folder.
    void couldNotSave(const QString &reason);

private:
    struct Layout;
    struct Job;
    void ensureRead() const;
    Layout *find(const LayoutView &view) const;
    Layout *nearest(const LayoutView &view) const;
    Layout &own(const LayoutView &view); // Made from the nearest if need be.
    void touch(Layout &layout);
    void dropGone(Layout &layout, const std::optional<FigureIndex> &index) const;
    static std::unique_ptr<Layout> fromJson(const QJsonObject &json);
    static QJsonObject toJson(const Layout &layout);
    void startJob();
    void finishJob();
    static void run(Job &job);

    QString m_folder;
    mutable bool m_read = true; // The folder has been read.
    mutable std::vector<std::unique_ptr<Layout>> m_layouts;
    QStringList m_forgottenFiles; // To be taken away: their layouts are gone here.
    QString m_copyPrintsFrom; // Save As: the folder the records of prints come from.
    int m_serial = 0;
    bool m_toldFailure = false;
    std::function<std::optional<FigureIndex>()> m_counts;
    QTimer *m_timer;
    std::unique_ptr<Job> m_job;
    quint64 m_lastJob = 0;
};

} // namespace vn
