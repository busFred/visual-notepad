// File > Pack into One File: a copy of a document as one file (a TextPack,
// Pack.h) with the pictures it shows, its reading layouts and the records of
// its prints. The document and its files stay as they are.
//
// The pack is made to be sent to others. So nothing the app writes into it
// tells where on this computer anything was: every picture from here has an
// address "assets/<name>" in the packed text, those that could not go in too,
// and the user is asked first when files from elsewhere go in or the text
// itself names places here (question()).
#pragma once

#include "vn_core_bridge/lib.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <utility>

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
Plan plan(const QString &text, const QString &baseDirectory, const core::RenderOptions &options);

// What to ask before the pack is made; empty if there is nothing to ask:
// every picture is there and comes from the document's folder.
QString question(const Plan &plan);
// What to say afterwards; empty if all that is in the document is in the pack.
QString report(const Plan &plan);

struct Job
{
    Plan plan;
    bool crlf = false; // The text's line endings.
    QList<std::pair<QString, QJsonObject>> layouts; // ReadingLayouts::exported
    QString documentPath; // For the records of its prints
    QString target;
};
// Makes the pack and puts it in its place, whole or not at all. Any thread.
bool run(const Job &job, QString *error);

} // namespace vn::pack
