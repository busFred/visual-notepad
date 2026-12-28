// An open TextPack (https://textbundle.org/spec/): one file with a document,
// its pictures and its layouts in it. Its ZIP is core/src/pack.rs's; here is
// where it is while it is open: unpacked in a folder of the app's own that
// only the user may look into, gone when the last to use it lets go.
//
//     <data folder>/packs/<process>/<number>/
//         bundle/     info.json, text.md, assets/, reading/, printing/
//         kept.zip    the entries we do not know, as they are
//
// The folder "bundle" is the document's folder to the rest of the app: for
// its pictures ("assets/a.png") and its layouts (LayoutFolder.h).
//
// Packs come from strangers: what may be unpacked, and where to, is decided
// in the core. Nothing in one is ever opened or run by itself.
#pragma once

#include <QByteArray>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>

namespace vn {

class Pack
{
public:
    // By its name: ".textpack".
    static bool isPackPath(const QString &path);

    // Unpacks a pack's bytes; null, and why in *error, if it cannot be. Any thread.
    static std::shared_ptr<Pack> unpack(const QByteArray &zip, QString *error);
    // An empty one, for a document to be packed. (Null: no place for it.)
    static std::shared_ptr<Pack> create(const QString &name, QString *error);
    // The folder of a pack that was open when the app ended without closing
    // it (hot exit, a crash), by its folderName(): moved to this process.
    // Null if it is not there or another process has it.
    static std::shared_ptr<Pack> adopt(const QString &folderName);
    ~Pack(); // Removes the folder, unless keepFolder().

    Pack(const Pack &) = delete;
    Pack &operator=(const Pack &) = delete;

    // The document's folder, and its text's file in it.
    QString bundle() const { return m_folder + QStringLiteral("/bundle"); }
    QString textPath() const { return bundle() + u'/' + m_text; }
    // The name whose ending says what the text is.
    QString languageName() const;
    // Entries kept but not used, and pictures not unpacked as their names
    // (or what they are) would not be safe.
    int keptEntries() const { return m_kept; }
    int unsafePictures() const { return m_unsafe; }

    // The text as the pack has it on disk, as bytes of its encoding.
    std::optional<QByteArray> savedText(QString *error = nullptr) const;

    // The bytes of the pack as it is now, with this text. `content`, the same
    // as characters, says which of the pictures added here it shows: one
    // pasted and taken out again does not go along. No text: the one saved,
    // with the pictures saved with it. Any thread; one at a time.
    std::optional<QByteArray> build(const std::optional<QByteArray> &text, const QString &content, QString *error);
    // What build() gave last is on disk now (`text` as there, if one was given).
    void setSaved(const std::optional<QByteArray> &text);
    // Whether reading/ or printing/ changed since the pack was read or written.
    bool layoutsChanged() const;

    // The files in assets/ the pack is saved with ("a.png", "sub/b.png").
    QStringList assets(const QString &content) const;

    // For the session file: which folder this is; keeps it when the app ends.
    QString folderName() const;
    void keepFolder() { m_keep = true; }
    bool isFolderKept() const { return m_keep; }
    // Removes the folders of processes that ended without doing so, but for
    // those named here (folderName).
    static void removeLeftovers(const QSet<QString> &keep);

    static constexpr char identifier[] = "io.github.busfred.visnotepad";

private:
    Pack() = default;
    static std::shared_ptr<Pack> make(QString *error);
    bool writeState() const;
    QByteArray layoutsNow() const;
    QByteArray info() const;

    QString m_folder;
    QString m_root; // In the ZIP: "" or "Name.textbundle/"
    QString m_text = QStringLiteral("text.md");
    int m_kept = 0;
    int m_unsafe = 0;
    bool m_keep = false;
    mutable QMutex m_mutex; // For these: a save is on a helper thread.
    QSet<QString> m_savedAssets; // Those it has on disk.
    QByteArray m_savedLayouts;   // (A hash: layoutsNow.)
    QSet<QString> m_builtAssets; // What setSaved() makes of the two.
    QByteArray m_builtLayouts;
    std::optional<QByteArray> m_unwritten; // The text saved last, if textPath() could not be written.
    bool m_stale = false; // Then textPath() is an older one, or gone: never the saved text.
};

namespace pack {

// Copies a file into the document's assets/ (`bundle` is Pack::bundle()),
// under its name made safe and free, and returns the name; one that is there
// already with the same contents is taken. Empty, and why in *error, if not.
QString addAsset(const QString &bundle, const QString &path, QString *error);
// A free name in assets/ for a new file.
QString freeAssetName(const QString &bundle, const QString &name);
// "assets/<name>" as an address in Markdown or HTML.
QString assetAddress(const QString &name);
// A file name that is safe on every system, its ending kept.
QString safeAssetName(const QString &name);
// `name`, or "name-2.png", ..., the first not in `taken` (folded: toCaseFolded).
QString freeName(const QString &name, const QSet<QString> &taken);

} // namespace pack

} // namespace vn
