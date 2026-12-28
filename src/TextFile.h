// One open file, shared by every tab that shows it, like a VS Code text
// model: the QTextDocument with its highlighter and Markdown model, and the
// per-file state that goes with it (path, encoding, line ending, language,
// indentation, link diagnostics, modified state and what is on disk).
//
// Files with a path are kept in a process-wide registry keyed by canonical
// path, so all windows share one TextFile per file; tabs hold it through a
// shared_ptr and it goes away with the last one. Untitled files are never
// shared through the registry.
//
// Changes on disk are watched: a file without unsaved changes reloads in
// place (as one undoable edit that keeps the carets, like VS Code); a
// modified one is only marked changedOnDisk and a later save reports a
// conflict instead of overwriting. A deleted file is marked orphaned after a
// short recheck and recovers when the file comes back.
//
// A TextPack (pack/Pack.h) is one file too: what is on disk, its hash and
// its changes are the pack's; the document is the text in it, and the folder
// it is unpacked in is where its pictures and layouts are (contentFolder()).
#pragma once

#include "Encodings.h"
#include "editor/Indentation.h"
#include "editor/TextView.h"
#include "markdown/Folding.h"

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class QTextDocument;
class QTimer;

namespace vn {

class BareAlgorithms;
class DocumentTab;
class Highlighter;
class MarkdownModel;
class Pack;
class ReadingLayouts;
// Private to TextFile.cpp: a decoded file, and the worker of loadAsync().
namespace load {
struct Decoded;
struct Job;
} // namespace load
namespace reload {
struct Job;
} // namespace reload
namespace saving {
struct Job;
struct Queued;
} // namespace saving

class TextFile : public QObject, public std::enable_shared_from_this<TextFile>
{
    Q_OBJECT

public:
    enum class LineEnding { LF, CRLF };
    using Encoding = QString;

    // A new untitled file, not in the registry.
    static std::shared_ptr<TextFile> create();
    // A file of `path` whose reading is put off, for a session restore with
    // many tabs: it has its path (and is registered under it) but no text
    // until ensureLoaded(), which everything that reads or changes the text
    // calls first (a tab calls it when it is shown). Not for a file that
    // is missing: the caller looks first.
    static std::shared_ptr<TextFile> createDeferred(const QString &path);
    // The registered file for `path` (any spelling of it), or null.
    static std::shared_ptr<TextFile> find(const QString &path);
    // A file loading on a worker, to share the load between windows.
    static std::shared_ptr<TextFile> findLoading(const QString &path);
    // Every live file, registered or not.
    static QList<TextFile *> all();
    // Looks at every file on disk again soon; for window activation.
    static void checkAllOnDisk();
    // For tests: whether any file waits for its turn to be looked at again.
    static bool hasDiskChecksPending();

    ~TextFile() override;

    // Returns false and sets errorString() on failure. Loading registers the
    // file under its path unless another file already is.
    bool load(const QString &path);
    // load() for a file nobody shows yet (no views, no text), without
    // blocking: a worker thread reads, decodes and builds the document, and
    // loadFinished() follows from the event loop; until then the file is
    // untouchable (it has no text, path or registry entry, and must not be
    // given to a view). Meant for files too big to load synchronously
    // (largeLoadBytes). On failure errorString() says why.
    void loadAsync(const QString &path);
    // Whether loadAsync() is still running.
    bool isLoading() const;
    // Whether the text is still to be read (createDeferred()).
    bool isDeferred() const { return m_deferred; }
    // Reads a deferred file now. False when that failed (errorString() says
    // why; the file stays empty). True for any other file.
    bool ensureLoaded() const;
    // Stops loadAsync() and waits for the worker (a few ms); no loadFinished()
    // follows and the file stays empty. Also what destroying the file does.
    void cancelLoad();
    // Whether a loadAsync() of `path` (any spelling of it) is running.
    static bool isLoadingPath(const QString &path);
    // The size from which callers should prefer loadAsync() to load().
    static constexpr qint64 largeLoadBytes = 512 * 1024;
    // Files this big are opened only after the user agrees (MainWindow).
    static constexpr qint64 confirmLoadBytes = qint64(200) * 1024 * 1024;
    // Why a pipe or device was not read.
    static QString notRegularFileError();
    bool reopenWithEncoding(const Encoding &encoding);
    // Unsaved content from hot exit; the file is marked modified. The disk
    // baseline for conflict detection is what is on disk now unless
    // setDiskBaseline() is called afterwards.
    // `packFolder`: of a pack, the folder it was open in (Pack::folderName),
    // with the pictures added since the last save.
    void loadBackup(const QString &path, const QString &content, const Encoding &encoding, LineEnding lineEnding,
                    const QString &packFolder = QString());
    // Fails with hasSaveConflict() set when `path` is this file's path and
    // its content on disk changed since it was loaded or last saved, unless
    // `overwrite`. Saving under another path moves the file (and every tab
    // showing it) to that path; that fails if the path is open as another
    // file. A pack saved as another kind of file is unpacked beside it: that
    // fails if there are other files where its pictures go (replacedBySave),
    // unless `overwrite`.
    bool save(const QString &path, bool overwrite = false);
    // Manual and automatic saves to the current path only. False means the
    // caller should use save() (small or untitled file). A second request
    // shares the write or queues one more snapshot if it has changed.
    enum class SaveMode { Manual, Automatic };
    bool saveInBackground(DocumentTab *requester = nullptr, SaveMode mode = SaveMode::Manual);
    bool isSaving() const { return m_save != nullptr; }
    // Finish any pending writes before using the result or replacing the
    // document. Forced shutdown cannot display a failure dialog.
    bool waitForSave(bool reportFailure = true);
    // Keep everyday saves synchronous. At 8 MiB a synchronous UTF-8 save
    // took a median 19 ms (LF) or 26 ms (CRLF) on the Linux test machine.
    // Use the same limit for bytes on disk and UTF-16 units in the document
    // to cover multibyte files and text grown since opening without scanning.
    static constexpr qsizetype largeSaveChars = 8 * 1024 * 1024;
    // Tests only. Zero restores the default.
    static void setSaveThresholdForTests(qsizetype size);
    // For tests: reads of files fail as if the disk gave up part of the way.
    static void setReadFaultForTests(bool fail);
    // Tests only. Called on the worker before encoding and after writing.
    enum class SaveStage { BeforeEncode, BeforeWrite, AfterWrite, BeforeReplace };
    static void setSaveHook(std::function<void(SaveStage)> hook);
    // Reloads from disk, discarding unsaved changes, as one undoable edit.
    bool revert();

    QString path() const { return m_path; }
    // The pack this is the text of (null: an ordinary file).
    const std::shared_ptr<Pack> &pack() const { return m_pack; }
    // The folder relative addresses of pictures start from: the file's, or
    // the one its pack is unpacked in. Empty for an untitled file.
    QString contentFolder() const;
    // The folder of its layouts and records of prints (layouts::Part).
    QString layoutFolder() const;
    // The file a relative path in the document names: in the pack, if it is
    // there, else beside the file.
    QString linkedFile(const QString &path) const;
    // The files (names in assets/) that saving a pack as `path` would replace
    // by others.
    QStringList replacedBySave(const QString &path) const;
    // Writes changed layouts into the pack, with the text as last saved, on a
    // helper thread; the app waits for it before it ends. When the last tab
    // closes; not if the pack on disk is not the one read.
    void savePackLayouts();
    QString displayName() const;
    QString errorString() const { return m_error; }
    QTextDocument *document() const { return m_doc; }
    QString text() const;
    // text() before its block separators (U+2029) became newlines: only the
    // copy, so a worker can do the rest.
    QString rawText() const;
    bool isModified() const;
    bool isMarkdown() const;
    // A file that is one diagram (Mermaid's .mmd and .mermaid, Graphviz's
    // .dot and .gv, or as its language is set). One too large to be drawn
    // when it was opened (or given its language) is only text.
    folding::DiagramLanguage diagram() const;
    // It can be shown rendered: Markdown, or a diagram.
    bool hasVisualView() const { return isMarkdown() || diagram() != folding::DiagramLanguage::None; }
    QString languageName() const;
    QString definitionName() const;
    void setLanguage(const QString &definitionName);
    bool languageOverridden() const { return m_languageOverridden; }
    LineEnding lineEnding() const { return m_lineEnding; }
    void setLineEnding(LineEnding lineEnding);
    Encoding encoding() const { return m_encoding; }
    void setEncoding(const Encoding &encoding);

    // Brings what was deferred while no view was visible up to date; a view
    // calls it when it is shown.
    void applyPendingSettings();
    indentation::Settings indentation() const { return m_indentation; }
    bool indentationOverridden() const { return m_indentationOverridden; }
    void setIndentation(const indentation::Settings &indentation);
    void detectIndentation();
    void convertIndentation(bool toSpaces);

    const QList<TextView::Diagnostic> &diagnostics() const { return m_diagnostics; }
    // Created on first use, dropped when the file stops being Markdown
    // or a diagram
    // (after definitionChanged, so views can let go of it first).
    MarkdownModel *markdownModel();
    const MarkdownModel *existingMarkdownModel() const { return m_model; }
    // The algorithms outside code blocks, for the bar about them. Created on
    // first use; for Markdown only.
    BareAlgorithms *bareAlgorithms();
    // How the user likes to read the document, kept beside it (made on first
    // use; nothing is read before it is asked for).
    ReadingLayouts *readingLayouts();

    // The file was deleted (or moved away) on disk.
    bool isOrphaned() const { return m_orphaned; }
    // The file changed on disk while this one had unsaved changes.
    bool isChangedOnDisk() const { return m_changedOnDisk; }
    // The last save failed because the disk content changed.
    bool hasSaveConflict() const { return m_saveConflict; }
    // What conflict detection compares the disk against.
    struct DiskState
    {
        bool known = false;
        QDateTime modified;
        qint64 size = 0;
        QByteArray hash;
        bool isSymLink = false;
        QString symLinkTarget;
    };
    DiskState diskBaseline() const { return m_disk; }
    void setDiskBaseline(const DiskState &state);
    // Compares the disk with the baseline: now, or ~100 ms later (as after a
    // change notification or window activation). Scheduled checks of one file
    // are at least half a second apart, so a file written continuously
    // (a growing log) is not re-read and reloaded on every write; the check
    // after the last write still comes.
    void checkDisk();
    void scheduleDiskCheck();

    // Tabs showing this file that are not being closed.
    QList<DocumentTab *> views() const { return m_views; }
    // Puts the text typed in an open box over a table's cell into the
    // document. The box stays open. To be called before anything that asks
    // whether there are unsaved changes, or takes the text elsewhere.
    void takeCellText();
    void addView(DocumentTab *view);
    void removeView(DocumentTab *view);

    // Hot exit backup file name, shared by all tabs of the file.
    QString backupName() const { return m_backupName; }
    void setBackupName(const QString &name) { m_backupName = name; }
    // Counts text changes (edits, undo/redo, reloads; not highlighting), so
    // a backup or an outline can tell whether it is still current.
    quint64 changeSerial() const { return m_changeSerial; }
    // changeSerial() when the backup was last written.
    quint64 backupSerial() const { return m_backupSerial; }
    void setBackupSerial(quint64 serial) { m_backupSerial = serial; }
    // False for files too large to highlight without blocking (see
    // updateHighlighting()), whatever view is shown.
    bool isHighlighted() const { return m_highlighted; }
    // Whether the highlighter is running on the document. A file is only
    // highlighted while a view shows its source (or it has no views), and not
    // before one does: see syncHighlighting().
    bool isHighlighting() const;
    // Starts the highlighter, if the file may be highlighted and a view shows
    // its source now, with a view that just came to. Highlights the whole
    // document at once (or in slices, see setHighlightInSlices), without a
    // text change.
    void syncHighlighting(bool afterPaint = false);
    // Whether highlighting in slices has more to do.
    bool isHighlightPending() const;
    // Big texts are highlighted a few milliseconds at a time from the event
    // loop, the lines on screen first, instead of at once (see Highlighter).
    // Process-wide; main() turns it on.
    static void setHighlightInSlices(bool on);

Q_SIGNALS:
    // loadAsync() ended; `ok` as load() returns it.
    void loadFinished(bool ok);
    void savingChanged();
    void saveFailed(DocumentTab *requester, bool automatic);
    // Around the edit that takes in what another program wrote (a revert the
    // user asked for is not told of). `grew`: the text goes on where it ended.
    // `appends`: it only adds to the end.
    void reloadStarting(bool appends);
    void reloaded(bool grew);
    void modificationChanged(bool modified);
    void contentsChanged();
    // The text was replaced wholesale (load, backup, encoding reopen): views
    // put their caret at the start.
    void contentReset();
    // Encoding, line ending or language changed.
    void formatChanged();
    // The syntax definition may have changed; sent before formatChanged.
    void definitionChanged();
    void indentationChanged();
    void pathChanged();
    void diagnosticsChanged();
    // Orphaned or changed-on-disk state changed.
    void diskStateChanged();
    // Lines (block numbers) [first, last] have new syntax colours.
    void highlighted(int first, int last);

private:
    TextFile();
    bool loadDeferred();
    // (No encoding: as the bytes say.)
    bool applyBytes(const QString &path, const QByteArray &bytes, const std::optional<Encoding> &encoding);
    std::optional<QByteArray> savedTextOf(const QString &path, const QByteArray &bytes, std::shared_ptr<Pack> &pack);
    void setPack(const std::shared_ptr<Pack> &pack);
    bool unpackTo(const QString &path, const QByteArray &text, bool overwrite);
    // The part of loading that follows decoding, with the text already in the
    // document (loadAsync) or still to be set.
    void applyDecoded(const QString &path, load::Decoded &decoded, bool documentBuilt);
    void finishLoad();
    void startSave(DocumentTab *requester, SaveMode mode);
    void startSave(DocumentTab *requester, saving::Queued &&queued);
    void queueSave(SaveMode mode);
    bool finishSave(bool reportFailure);
    bool matchesSnapshot() const;
    bool linkChanged(const DiskState &now) const;
    void cancelReload();
    void finishReload();
    void applyRevertedContent(QString content, LineEnding lineEnding, const DiskState &disk, bool appendOnly,
                              const std::shared_ptr<Pack> &pack, bool automatic);
    // Replaces the text by the changed middle only, as one undo step.
    // True if the text only goes on from its last line (see reloaded()).
    bool replaceText(const QString &content);
    void setPath(const QString &path);
    // `chars`: the length of the text about to be set, or -1: of the text there is.
    void updateDefinition(qsizetype chars = -1);
    indentation::Settings defaultIndentation() const;
    void setEffectiveIndentation(const indentation::Settings &indentation);
    void refreshIndentation();
    void scheduleLinkCheck();
    void checkLinks();
    QList<TextView::Diagnostic> brokenLinks() const;
    void setOrphaned(bool orphaned);
    void setChangedOnDisk(bool changed);
    void rememberDisk(const QByteArray &bytes);
    void forgetDiskContents();
    // checkDisk() without updating the watches; the registry does that once
    // for a batch of checks.
    void compareWithDisk();
    void updateHighlighting(bool highlightable);
    bool wantsHighlighting() const;
    friend class TextFileRegistry;

    QTextDocument *m_doc;
    Highlighter *m_highlighter;
    MarkdownModel *m_model = nullptr;
    BareAlgorithms *m_bareAlgorithms = nullptr;
    ReadingLayouts *m_layouts = nullptr;
    std::shared_ptr<Pack> m_pack;
    bool m_toldPackReadOnly = false;
    QTimer *m_linkTimer;
    QList<TextView::Diagnostic> m_diagnostics;
    QList<DocumentTab *> m_views;
    std::unique_ptr<load::Job> m_load;
    std::unique_ptr<reload::Job> m_reload;
    std::unique_ptr<saving::Job> m_save;
    bool m_deferred = false;
    bool m_loadingDeferred = false;
    bool m_indentationStale = false;
    QString m_path;
    QString m_error;
    QString m_backupName;
    LineEnding m_lineEnding = LineEnding::LF;
    Encoding m_encoding = encoding::utf8;
    bool m_languageOverridden = false;
    bool m_diagramFits = true; // Not longer than what is drawn: see diagram().
    QString m_languageOverride;
    indentation::Settings m_indentation;
    bool m_indentationOverridden = false;
    DiskState m_disk;
    bool m_standIn = false; // loadBackup() found neither the pack's folder nor a pack: m_pack is an empty one.
    bool m_orphaned = false;
    bool m_changedOnDisk = false;
    bool m_saveConflict = false;
    bool m_highlighted = true;
    // Cached key::validateLinks, read on every keystroke otherwise.
    bool m_validateLinks = false;
    quint64 m_changeSerial = 0;
    quint64 m_backupSerial = 0;
    // When the disk was last compared (TextFileRegistry's clock), -1 if never.
    qint64 m_lastDiskCheck = -1;
};

// Opens `path` for reading only if it is an ordinary file, decided on the
// opened file itself: a pipe or device put in its place between a check and
// the open cannot hang the read. Also for pictures.
bool openRegularFile(QFile &file, const QString &path, QString *error = nullptr);

} // namespace vn
