// How a document was printed: a record of each print, in the "printing" part
// of its layout folder (LayoutFolder.h), with the settings it was printed
// with. Its file is named by the local date and time ("2026-12-28
// 03.15.json"), or by the name the user gave it. The print settings files
// from before ("notes.md.v1.vnprint" beside the document) are listed and read
// too, and never changed.
#pragma once

#include "print/PrintSettings.h"

#include <QDateTime>
#include <QList>
#include <QString>

#include <optional>

namespace vn::print {

struct PrintRecord
{
    QString file;  // Its name in the folder, or beside the document (old): what to call it by here
    QString name;  // "2026-12-28 03.15"; an old one's: its file name
    QString alias; // As the user named it; empty: not named
    QDateTime printed;     // UTC; the first time...
    QDateTime lastPrinted; // ... and the last (old ones: when the file was written)
    int pages = 0;         // How many were printed the last time; 0: not known
    bool old = false;      // A .vnprint file: it can only be read
    PrintSettings settings;
    QString shownName() const { return alias.isEmpty() ? name : alias; }
};

class PrintRecords
{
public:
    // Of the document at this path, with its layout folder beside it, or
    // `folder` (a packed document's). Reads and writes when asked: nothing is
    // kept here, and nothing is made before the first record.
    explicit PrintRecords(const QString &documentPath, const QString &folder = QString());

    // Newest first, by when they were last printed.
    QList<PrintRecord> list() const;
    std::optional<PrintRecord> read(const QString &file) const;

    // The document was printed with these settings, now: a new record, or, if
    // one has the same settings, only the time in it (and the number of
    // `pages`, if known). Returns its file; empty (and why in *error) if it
    // could not be written. Then only the newest mostUnnamed of those without
    // a name of the user's stay: never fewer named ones, old ones or ones of
    // a newer version of the app.
    QString add(const PrintSettings &settings, QString *error = nullptr) const;
    QString add(const PrintSettings &settings, const QDateTime &now, QString *error = nullptr, int pages = 0) const;
    static constexpr qsizetype mostUnnamed = 50;
    // Names it (empty: by its date and time again); its file is named so too.
    // Returns its file; empty if that failed. Not for old ones.
    QString rename(const QString &file, const QString &alias, QString *error = nullptr) const;
    bool remove(const QString &file, QString *error = nullptr) const;

    // For Save As: the records in the folder `from`, copied to `to` unless
    // there are some.
    static void copyAll(const QString &from, const QString &to);

    static constexpr char formatName[] = "visual-notepad-print-record";
    static constexpr int version = 1;

private:
    void removeOldest(const QString &keep) const;

    QString m_document;
    QString m_folder;
};

} // namespace vn::print
