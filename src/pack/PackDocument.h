// File > Pack into One File: a copy of a document as one file (a TextPack,
// Pack.h) with the pictures it shows, its reading layouts and the records of
// its prints. The document and its files stay as they are.
//
// The pack is made to be sent to others. So nothing the app writes into it
// tells where on this computer anything was: every picture from here has an
// address "assets/<name>" in the packed text, those that could not go in too,
// and the user is asked first when files from elsewhere go in or the text
// itself names places here (question()).
//
// From a pack that is open it is a clean copy to send: what the text shows or
// links to now, without the pictures left over in the pack and without what
// other apps keep in it.
#pragma once

#include "vn_core_bridge/lib.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <memory>
#include <utility>

namespace vn {
class Pack;
}

namespace vn::pack {

struct Plan
{
    QString text; // As it is packed.
    struct Picture
    {
        QString file; // On this computer
        QString name; // In assets/
        bool outside = false; // Not in the document's folder (or one in it)
    };
    QList<Picture> pictures; // Each file once.
    // Pictures that stay out, as written: no such file, none the app reads,
    // on another computer.
    QStringList missing;
    // Of an open pack: files in its assets/ that the text links to, or has as
    // pictures the app cannot read. They go in too.
    QList<Picture> files;
    // ... and what stays out: pictures the text no longer shows and other
    // files it does not name (names in assets/), and how many entries the app
    // does not use (Pack::keptEntries).
    bool fromPack = false;
    QStringList unusedPictures;
    QStringList unusedFiles;
    int otherEntries = 0;
    // Lines (from 1) of pictures whose addresses could not be changed.
    QList<int> unchanged;
    // Links to files on this computer, as written: they stay, the files do not go in.
    QStringList links;
    QStringList fullPaths; // Those of them that name folders of this computer.

    // What the layouts and the records of prints call the figures, and what
    // they are called in the packed text.
    using Figure = std::pair<QString, int>; // figures::pictureId, and which of them
    QHash<Figure, Figure> figures;
    QHash<QString, QString> items; // print::MarkdownSource::Item::id, and the hash in it
};

// Looks at the document (the pictures' files too, not at what is in them but
// for what kind they are). `baseDirectory`: where its pictures' addresses
// start (empty: an untitled one's, where only full paths lead anywhere).
// `source`: the open pack the text is in, if it is one; its files keep their
// names and addresses.
Plan plan(const QString &text, const QString &baseDirectory, const core::RenderOptions &options,
          const Pack *source = nullptr);

// What to ask before the pack is made; empty if there is nothing to ask:
// every picture is there and comes from the document's folder, and nothing
// that is in an open pack stays out.
QString question(const Plan &plan);
// What to say afterwards; empty if all that is in the document is in the pack.
QString report(const Plan &plan);

struct Job
{
    Plan plan;
    bool crlf = false; // The text's line endings.
    QList<std::pair<QString, QJsonObject>> layouts; // ReadingLayouts::exported
    QString documentPath; // For the records of its prints...
    QString layoutFolder; // ... and where they are (TextFile::layoutFolder).
    std::shared_ptr<Pack> source; // Keeps an open pack unpacked meanwhile.
    QString target;
};
// Makes the pack and puts it in its place, whole or not at all. Any thread.
bool run(const Job &job, QString *error);

} // namespace vn::pack
