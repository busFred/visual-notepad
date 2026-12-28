#include "TextFile.h"

#include "DocumentTab.h"

#include "SafeWrite.h"
#include "Settings.h"
#include "Theme.h"
#include "editor/DocumentLayout.h"
#include "editor/Highlighter.h"
#include "layouts/LayoutFolder.h"
#include "layouts/ReadingLayouts.h"
#include "markdown/BlockRenderer.h"
#include "markdown/MarkdownEditing.h"
#include "markdown/BareAlgorithms.h"
#include "markdown/MarkdownModel.h"
#include "pack/Pack.h"
#include "print/ReplacingFile.h"

#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/Theme>

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QPointer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStringDecoder>
#include <QTextCursor>
#include <QTextDocument>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <future>
#include <memory>
#include <system_error>
#include <vector>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vn {

namespace {

// Like VS Code's recheck before marking a model orphaned (network shares
// report deletes that did not happen), and enough to let a burst of change
// notifications from one write settle.
constexpr int diskCheckDelayMs = 100;
// Scheduled checks of one file are at least this far apart: each one that
// finds a change reads, hashes and reloads the whole file.
constexpr int diskRecheckIntervalMs = 500;

// Above either limit a file is not syntax highlighted: colouring it takes
// seconds, even in slices (see Highlighter), and keeps a format list and a
// line state per line. The language (and so Markdown editing and the visual
// view) is unaffected; the source view just shows plain text. Decided on
// each load, not while typing.
constexpr qsizetype largeFileChars = 5 * 1024 * 1024;
constexpr qsizetype largeFileLines = 100'000;

QString keyFor(const QString &path)
{
    if (path.isEmpty())
        return {};
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
}

QString watchPathFor(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

// SHA-1 stays: session.json stores it ("diskHash") to notice changes made
// while the app was not running, and it runs at disk-read speed.
QByteArray hashOfView(QByteArrayView bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha1);
}

QByteArray hashOf(const QByteArray &bytes)
{
    return hashOfView(bytes);
}

qint64 now()
{
    static const QElapsedTimer clock = [] {
        QElapsedTimer timer;
        timer.start();
        return timer;
    }();
    return clock.elapsed();
}

// What the link at `info` points to, for showing in messages (works for
// dangling links too).
QString linkDestination(const QFileInfo &info)
{
    const QString target = info.symLinkTarget();
    return target.isEmpty() ? info.readSymLink() : target;
}

void recordLinkState(const QFileInfo &info, TextFile::DiskState &disk)
{
    disk.isSymLink = info.isSymLink();
    disk.symLinkTarget = disk.isSymLink ? info.readSymLink() : QString();
}

// Opens `path` for reading only if it is a regular file, without ever blocking
// on a FIFO or reading a device. On Unix, O_NONBLOCK prevents open() from
// waiting for a FIFO writer and fstat() checks the opened descriptor directly.
bool openRegularFileHere(QFile &file, const QString &path, QString *error)
{
    file.setFileName(path);
#ifdef Q_OS_UNIX
    const QByteArray encoded = QFile::encodeName(path);
    int fd = -1;
    do {
        fd = ::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (error)
            *error = QString::fromStdString(std::generic_category().message(errno));
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int err = errno;
        ::close(fd);
        if (error)
            *error = QString::fromStdString(std::generic_category().message(err));
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        if (error)
            *error = TextFile::notRegularFileError();
        return false;
    }
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags >= 0 && (flags & O_NONBLOCK))
        ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        const QString err = file.errorString();
        ::close(fd);
        if (error)
            *error = err;
        return false;
    }
    return true;
#else
    const QFileInfo info(path);
    if (!info.exists()) {
        if (error)
            *error = QObject::tr("File does not exist.");
        return false;
    }
    if (!info.isFile()) {
        if (error)
            *error = TextFile::notRegularFileError();
        return false;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.isSequential()) {
        file.close();
        if (error)
            *error = TextFile::notRegularFileError();
        return false;
    }
    return true;
#endif
}

// Whether a text is small enough to be syntax highlighted (see largeFileChars).
bool canHighlight(const QString &content)
{
    return content.size() <= largeFileChars && content.count(u'\n') < largeFileLines;
}

// The text with "\r\n" turned into "\n", and the line ending style the
// first line ending decides (used on save).
void normalizeLineEndings(QString &content, TextFile::LineEnding &lineEnding)
{
    const qsizetype lf = content.indexOf(u'\n');
    lineEnding = (lf > 0 && content.at(lf - 1) == u'\r') ? TextFile::LineEnding::CRLF : TextFile::LineEnding::LF;
    // Most files have no CR at all; replace() would scan (and may copy) anyway.
    if (content.contains(u'\r'))
        content.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
}

} // namespace

// For tests: makes the next reads fail part of the way through.
std::atomic_bool readFault{false};

// The whole of an open file, or nothing: a read that fails part of the way
// (a network share gone, a failing disk) must not pass for a shorter file,
// which would replace the document or become the baseline saves compare to.
std::optional<QByteArray> readWhole(QFile &file, QString *error = nullptr, const std::atomic_bool *cancel = nullptr)
{
    // In pieces, so that a cancel is noticed within a few milliseconds.
    constexpr qint64 pieceBytes = 8 * 1024 * 1024;
    QByteArray bytes;
    bytes.reserve(file.size());
    for (;;) {
        if (cancel && *cancel)
            return std::nullopt;
        const QByteArray piece = file.read(pieceBytes);
        if (piece.isEmpty())
            break;
        bytes += piece;
    }
    if (file.error() != QFileDevice::NoError || readFault) {
        if (error)
            *error = readFault ? TextFile::tr("The file could not be read to its end.") : file.errorString();
        return std::nullopt;
    }
    return bytes;
}

// The bytes of a file's text: the file's own, or those of the text in a pack,
// which is unpacked for it. Null, and why in *error, for a pack that is none.
static std::optional<QByteArray> textOf(const QString &path, const QByteArray &bytes, std::shared_ptr<Pack> &pack,
                                        QString *error)
{
    if (!Pack::isPackPath(path))
        return bytes;
    pack = Pack::unpack(bytes, error);
    return pack ? pack->savedText(error) : std::nullopt;
}

namespace load {

// A file's bytes, decoded and examined: everything load() works out before it
// touches the document, so that it can run on a worker thread.
struct Decoded
{
    QString content;
    QString encoding;
    TextFile::LineEnding lineEnding = TextFile::LineEnding::LF;
    TextFile::DiskState disk;
    bool highlightable = true;
    std::shared_ptr<Pack> pack;
};

// With `hash` false the disk state has no hash yet: the caller takes it
// itself, alongside other work.
Decoded decodeBytes(const QString &path, const QByteArray &bytes, const QString &encoding, bool hash = true)
{
    Decoded decoded;
    decoded.encoding = encoding;
    decoded.content = encoding::decode(bytes, encoding);
    normalizeLineEndings(decoded.content, decoded.lineEnding);
    decoded.highlightable = canHighlight(decoded.content);
    const QFileInfo info(path);
    decoded.disk = {true, info.lastModified(), info.size(), hash ? hashOf(bytes) : QByteArray()};
    recordLinkState(info, decoded.disk);
    return decoded;
}

// Insert the file in pieces this big, so that a cancel is noticed within a
// few milliseconds.
constexpr qsizetype insertPieceChars = 256 * 1024;

// loadAsync()'s worker. While it runs, the file's document belongs to the
// worker's thread and nothing else may touch it (see TextFile::loadAsync).
struct Job
{
    QString path;
    encoding::DetectOptions detect;
    QTextDocument *doc = nullptr;
    QThread *home = nullptr;
    QThread *thread = nullptr;
    std::atomic_bool cancel{false};
    // Results, valid once the thread has finished.
    bool ok = false;
    QString error;
    Decoded decoded;
};

void run(Job &job)
{
    // The document goes home whatever happens.
    struct GiveBack
    {
        Job &job;
        ~GiveBack() { job.doc->moveToThread(job.home); }
    } giveBack{job};

    // What the disk said before the read: a change while it runs then shows
    // as one to the check that follows the load.
    const QFileInfo before(job.path);
    const QDateTime modified = before.lastModified();
    const qint64 size = before.size();
    const bool isSymLink = before.isSymLink();
    const QString symLinkTarget = isSymLink ? before.readSymLink() : QString();
    QFile file;
    if (!openRegularFile(file, job.path, &job.error))
        return;
    std::optional<QByteArray> whole = readWhole(file, &job.error, &job.cancel);
    if (!whole || job.cancel)
        return;
    QByteArray bytes = std::move(*whole);
    whole.reset();
    // The SHA-1 of ten megabytes takes as long as decoding them: do both at
    // once (the future's copy of the bytes shares them), and building the
    // document goes on while it finishes.
    auto hash = std::async(std::launch::async, [bytes] { return hashOf(bytes); });
    std::shared_ptr<Pack> pack;
    const std::optional<QByteArray> own = textOf(job.path, bytes, pack, &job.error);
    if (!own || job.cancel)
        return;
    job.decoded = decodeBytes(job.path, *own, encoding::detect(*own, job.detect), false);
    job.decoded.pack = std::move(pack);
    job.decoded.disk.modified = modified;
    job.decoded.disk.size = size;
    job.decoded.disk.isSymLink = isSymLink;
    job.decoded.disk.symLinkTarget = symLinkTarget;
    bytes = QByteArray();

    // What QTextDocument::setPlainText() does, in pieces ending at a line end.
    // No undo steps are recorded; the stack is empty afterwards, as there.
    QTextDocument &doc = *job.doc;
    doc.setUndoRedoEnabled(false);
    QTextCursor cursor(&doc);
    const QString &text = job.decoded.content;
    for (qsizetype pos = 0; pos < text.size();) {
        if (job.cancel)
            return;
        qsizetype end = std::min(text.size(), pos + insertPieceChars);
        if (end < text.size()) {
            const qsizetype lf = text.indexOf(u'\n', end);
            end = lf < 0 ? text.size() : lf + 1;
        }
        cursor.insertText(text.mid(pos, end - pos));
        pos = end;
    }
    job.decoded.content = QString();
    job.decoded.disk.hash = hash.get();
    job.ok = true;
}

} // namespace load

namespace reload {

struct Result
{
    bool unchanged = false;
    bool decoded = false;
    bool appendOnly = false;
    QString content;
    TextFile::LineEnding lineEnding = TextFile::LineEnding::LF;
    TextFile::DiskState disk;
    std::shared_ptr<Pack> pack;
    bool failed = false; // A pack that cannot be read.
};

// Computes the hash (once, streaming across the old-size boundary when the
// append fast path may apply) and decodes either the appended tail or the
// full file.
Result processBytes(const QString &path, const QByteArray &bytes, const TextFile::DiskState &beforeDisk,
                    const TextFile::DiskState &expectedDisk, const QString &encoding,
                    TextFile::LineEnding expectedLineEnding, bool skipDecode)
{
    Result out;
    out.disk = beforeDisk;

    const bool isPack = Pack::isPackPath(path);
    const bool canTryAppend = !skipDecode && !isPack && encoding == encoding::utf8 && expectedDisk.known
                              && expectedDisk.size > 0 && !expectedDisk.hash.isEmpty()
                              && bytes.size() > expectedDisk.size;
    bool prefixMatched = false;
    if (canTryAppend) {
        QCryptographicHash hasher(QCryptographicHash::Sha1);
        hasher.addData(QByteArrayView(bytes).first(expectedDisk.size));
        const QByteArray prefixHash = hasher.result();
        hasher.addData(QByteArrayView(bytes).sliced(expectedDisk.size));
        out.disk.hash = hasher.result();
        prefixMatched = (prefixHash == expectedDisk.hash);
    } else {
        out.disk.hash = hashOf(bytes);
    }

    if (expectedDisk.known && out.disk.hash == expectedDisk.hash) {
        out.unchanged = true;
        return out;
    }
    if (skipDecode)
        return out;

    if (prefixMatched) {
        const unsigned char prev = static_cast<unsigned char>(bytes.at(expectedDisk.size - 1));
        const QByteArrayView tail = QByteArrayView(bytes).sliced(expectedDisk.size);
        const unsigned char next = static_cast<unsigned char>(tail.at(0));
        // Fall back to full decode if a CRLF or multi-byte UTF-8 sequence may
        // be split across the boundary, or if a CR in the tail could change an
        // LF file's detected line ending.
        // (0xEF: a byte order mark, which a decoder drops at the start of
        // what it is given but keeps in the middle of a file.)
        const bool boundarySafe = prev != '\r' && prev < 0xC0 && (next & 0xC0) != 0x80 && next != 0xEF;
        const bool eolSafe = expectedLineEnding == TextFile::LineEnding::CRLF || !tail.contains('\r');
        if (boundarySafe && eolSafe) {
            QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
            QString tailText = decoder.decode(tail);
            if (!decoder.hasError()) {
                TextFile::LineEnding tailEnding = expectedLineEnding;
                normalizeLineEndings(tailText, tailEnding);
                out.content = std::move(tailText);
                out.lineEnding = expectedLineEnding;
                out.appendOnly = true;
                out.decoded = true;
                return out;
            }
        }
    }

    const std::optional<QByteArray> text = textOf(path, bytes, out.pack, nullptr);
    if (!text) {
        out.failed = true;
        return out;
    }
    out.content = encoding::decode(*text, encoding);
    normalizeLineEndings(out.content, out.lineEnding);
    out.decoded = true;
    return out;
}

// Background reload job for files >= largeLoadBytes.
struct Job
{
    QString path;
    QString encoding;
    TextFile::LineEnding expectedLineEnding = TextFile::LineEnding::LF;
    TextFile::DiskState expectedDisk;
    quint64 expectedSerial = 0;
    bool skipDecode = false;
    QThread *thread = nullptr;
    quint64 id = 0;
    std::atomic_bool cancel{false};
    bool ok = false;
    Result result;
};

void run(Job &job)
{
    const QFileInfo before(job.path);
    TextFile::DiskState beforeDisk;
    beforeDisk.known = true;
    beforeDisk.modified = before.lastModified();
    beforeDisk.size = before.size();
    recordLinkState(before, beforeDisk);

    QFile file;
    if (!openRegularFile(file, job.path, nullptr))
        return;

    const std::optional<QByteArray> whole = readWhole(file, nullptr, &job.cancel);
    if (!whole || job.cancel)
        return;
    const QByteArray &bytes = *whole;

    job.result = processBytes(job.path, bytes, beforeDisk, job.expectedDisk, job.encoding, job.expectedLineEnding, job.skipDecode);
    job.ok = true;
}

} // namespace reload

namespace saving {

std::optional<QByteArray> encode(QString content, TextFile::LineEnding ending, const QString &codec, QString &error)
{
    if (ending == TextFile::LineEnding::CRLF)
        content.replace(u'\n', QStringLiteral("\r\n"));

    const std::optional<QByteArray> encoded = encoding::encode(content, codec);
    if (!encoded) {
        error = TextFile::tr("The document contains characters that %1 cannot represent. Save it as UTF-8 instead.")
                    .arg(encoding::label(codec));
        return std::nullopt;
    }
    return encoded;
}

bool checkDisk(const QString &path, const TextFile::DiskState &disk, bool &conflict, QString &error)
{
    // Inspect the path itself without following links so a symlink swapped
    // in after opening (including a dangling one) is never followed.
    const QFileInfo info(path);
    if (info.isSymLink()
        && (!disk.known || !disk.isSymLink || info.readSymLink() != disk.symLinkTarget || !info.exists())) {
        conflict = true;
        const QString target = QDir::toNativeSeparators(linkDestination(info));
        error = info.exists() ? TextFile::tr("The file is now a link to %1.").arg(target)
                              : TextFile::tr("The file is now a broken link to %1.").arg(target);
        return false;
    }
    // VS Code's FILE_MODIFIED_SINCE: the disk is not what we last saw.
    if (disk.known && info.exists() && (info.lastModified() != disk.modified || info.size() != disk.size)) {
        QFile file;
        if (openRegularFile(file, path, nullptr)) {
            // Unread, it cannot be told apart from a changed file.
            const std::optional<QByteArray> bytes = readWhole(file, &error);
            if (!bytes)
                return false;
            if (hashOf(*bytes) != disk.hash) {
                conflict = true;
                error = TextFile::tr("The file has been changed on disk since it was opened or last saved.");
                return false;
            }
        }
    }
    return true;
}

TextFile::DiskState baseline(const QString &path, const QByteArray &bytes)
{
    const QFileInfo info(path);
    TextFile::DiskState disk{true, info.lastModified(), info.size(), hashOf(bytes)};
    recordLinkState(info, disk);
    return disk;
}

// The bytes to write: the text's, or those of its pack with it. (`content`:
// the text again, for which of its pictures it shows.)
std::optional<QByteArray> fileBytes(const std::shared_ptr<Pack> &pack, const QByteArray &text, const QString &content,
                                    QString &error)
{
    return pack ? pack->build(text, content, &error) : std::optional<QByteArray>(text);
}

// Read and changed only on the window thread.
static qsizetype threshold = TextFile::largeSaveChars;

std::function<void(TextFile::SaveStage)> &saveHook()
{
    static std::function<void(TextFile::SaveStage)> hook;
    return hook;
}

// A save asked for while another runs: the document as it was at that
// moment. Taken later, the write would carry edits made after the request
// and mark them saved.
struct Queued
{
    TextFile::SaveMode mode;
    quint64 serial = 0;
    QString raw;
    QString codec;
    TextFile::LineEnding ending;
};

struct Job
{
    // Only the window thread touches these, even while the worker runs.
    QThread *thread = nullptr;
    quint64 id = 0;
    quint64 serial = 0;
    QPointer<DocumentTab> requester;
    TextFile::SaveMode mode;
    std::optional<Queued> again;

    QString path;
    QString raw;
    QString codec;
    TextFile::LineEnding ending;
    TextFile::DiskState expected;
    std::shared_ptr<Pack> pack;
    std::function<void(TextFile::SaveStage)> hook;

    bool ok = false;
    bool conflict = false;
    QString error;
    TextFile::DiskState disk;
};

void run(Job &job)
{
    if (job.hook)
        job.hook(TextFile::SaveStage::BeforeEncode);
    job.raw.replace(QChar::ParagraphSeparator, u'\n');
    const QString content = job.pack ? job.raw : QString();
    const auto encoded = encode(std::move(job.raw), job.ending, job.codec, job.error);
    if (!encoded || !checkDisk(job.path, job.expected, job.conflict, job.error))
        return;
    const auto bytes = fileBytes(job.pack, *encoded, content, job.error);
    if (!bytes)
        return;
    if (job.hook)
        job.hook(TextFile::SaveStage::BeforeWrite);
    // (Making a pack takes a while: looked at again.)
    if ((job.pack && !checkDisk(job.path, job.expected, job.conflict, job.error))
        || !writeFileSafely(job.path, *bytes, &job.error))
        return;
    if (job.pack)
        job.pack->setSaved(*encoded);

    job.disk = baseline(job.path, *bytes);
    job.ok = true;
    if (job.hook)
        job.hook(TextFile::SaveStage::AfterWrite);
}

} // namespace saving

// Every live TextFile, the path registry and the one file system watcher
// they share (each watcher costs an inotify instance on Linux).
class TextFileRegistry : public QObject
{
public:
    // Never destroyed: files may outlive the application object.
    static TextFileRegistry &instance()
    {
        static auto *registry = new TextFileRegistry;
        return *registry;
    }

    void add(TextFile *file) { m_files.append(file); }

    void remove(TextFile *file)
    {
        m_files.removeAll(file);
        m_pendingChecks.remove(file);
        m_loading.remove(file);
        unregister(file);
        updateWatches();
    }

    // Checks `file` against the disk once it is due: diskCheckDelayMs from
    // now, and no sooner than diskRecheckIntervalMs after its last check.
    void scheduleCheck(TextFile *file)
    {
        if (m_pendingChecks.contains(file))
            return;
        qint64 due = now() + diskCheckDelayMs;
        if (file->m_lastDiskCheck >= 0)
            due = std::max(due, file->m_lastDiskCheck + diskRecheckIntervalMs);
        m_pendingChecks.insert(file, due);
        armCheckTimer();
    }

    bool hasChecksPending() const { return !m_pendingChecks.isEmpty(); }

    void cancelCheck(TextFile *file)
    {
        if (m_pendingChecks.remove(file))
            armCheckTimer();
    }

    TextFile *findByKey(const QString &key) const { return m_byKey.value(key); }
    TextFile *find(const QString &path) const { return findByKey(keyFor(path)); }

    // Files whose loadAsync() has not finished, by path; they are not
    // registered (and so not found) until it has.
    void beginLoading(TextFile *file, const QString &path) { m_loading.insert(file, keyFor(path)); }
    void endLoading(TextFile *file) { m_loading.remove(file); }
    TextFile *findLoading(const QString &path) const
    {
        if (m_loading.isEmpty())
            return nullptr;
        const QString key = keyFor(path);
        return key.isEmpty() ? nullptr : m_loading.key(key);
    }

    // Only the registered owner may start a writer. Reuse the key computed
    // on open: canonicalizing a network path can itself block.
    bool canStartSave(TextFile *file) const
    {
        const QString key = m_byKey.key(file);
        return !key.isEmpty() && !m_loading.key(key);
    }

    // Registers the file under its current path if no other file has it.
    void rekey(TextFile *file)
    {
        unregister(file);
        const QString key = keyFor(file->path());
        if (!key.isEmpty() && !m_byKey.contains(key))
            m_byKey.insert(key, file);
    }

    QList<TextFile *> files() const { return m_files; }

    // Watches every file that exists and, for deleted ones, their directory
    // so a recreated file is noticed.
    void updateWatches()
    {
        QSet<QString> files;
        QSet<QString> dirs;
        files.reserve(m_files.size());
        for (const TextFile *file : std::as_const(m_files)) {
            if (file->path().isEmpty())
                continue;
            const QString path = watchPathFor(file->path());
            const QFileInfo info(path);
            if (info.exists())
                files.insert(path);
            else if (QFileInfo::exists(info.absolutePath()))
                dirs.insert(info.absolutePath());
        }
        const QStringList watchedFileList = m_watcher->files();
        const QStringList watchedDirList = m_watcher->directories();
        const QSet<QString> watchedFiles(watchedFileList.cbegin(), watchedFileList.cend());
        const QSet<QString> watchedDirs(watchedDirList.cbegin(), watchedDirList.cend());
        for (const QString &path : watchedFiles) {
            if (!files.contains(path))
                m_watcher->removePath(path);
        }
        for (const QString &path : watchedDirs) {
            if (!dirs.contains(path))
                m_watcher->removePath(path);
        }
        for (const QString &path : std::as_const(files)) {
            if (!watchedFiles.contains(path))
                m_watcher->addPath(path);
        }
        for (const QString &path : std::as_const(dirs)) {
            if (!watchedDirs.contains(path))
                m_watcher->addPath(path);
        }
    }

    // A save replaced the file by a new one (QSaveFile renames over it); a
    // watch on the old inode would never fire again.
    void rearm(const QString &path)
    {
        m_watcher->removePath(watchPathFor(path));
        updateWatches();
    }

private:
    TextFileRegistry()
        : m_watcher(new QFileSystemWatcher(this))
        , m_checkTimer(new QTimer(this))
    {
        m_checkTimer->setSingleShot(true);
        // A coarse timer may fire early, before the earliest check is due.
        m_checkTimer->setTimerType(Qt::PreciseTimer);
        connect(m_checkTimer, &QTimer::timeout, this, &TextFileRegistry::runDueChecks);
        connect(m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
            // Writes by rename leave the watch on the old file; drop it and
            // let the check add the path back.
            m_watcher->removePath(path);
            for (TextFile *file : std::as_const(m_files)) {
                if (!file->path().isEmpty() && watchPathFor(file->path()) == path)
                    file->scheduleDiskCheck();
            }
        });
        connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &dir) {
            for (TextFile *file : std::as_const(m_files)) {
                if (!file->path().isEmpty() && QFileInfo(watchPathFor(file->path())).absolutePath() == dir)
                    file->scheduleDiskCheck();
            }
        });
    }

    void armCheckTimer()
    {
        if (m_pendingChecks.isEmpty()) {
            m_checkTimer->stop();
            return;
        }
        const qint64 next = *std::min_element(m_pendingChecks.cbegin(), m_pendingChecks.cend());
        m_checkTimer->start(int(std::max<qint64>(0, next - now())));
    }

    void runDueChecks()
    {
        const qint64 time = now();
        QList<TextFile *> due;
        for (auto it = m_pendingChecks.begin(); it != m_pendingChecks.end();) {
            if (it.value() <= time) {
                due.append(it.key());
                it = m_pendingChecks.erase(it);
            } else {
                ++it;
            }
        }
        if (!due.isEmpty()) {
            // Watch first, then look, so a change in between is not missed;
            // once for the whole batch (window activation checks every file).
            updateWatches();
            for (TextFile *file : std::as_const(due)) {
                if (m_files.contains(file))
                    file->compareWithDisk();
            }
        }
        armCheckTimer();
    }

    void unregister(TextFile *file)
    {
        for (auto it = m_byKey.begin(); it != m_byKey.end();) {
            if (it.value() == file)
                it = m_byKey.erase(it);
            else
                ++it;
        }
    }

    QFileSystemWatcher *m_watcher;
    QTimer *m_checkTimer;
    // Files waiting for a disk check, with when it is due.
    QHash<TextFile *, qint64> m_pendingChecks;
    QList<TextFile *> m_files;
    QHash<QString, TextFile *> m_byKey;
    QHash<TextFile *, QString> m_loading;
};

std::shared_ptr<TextFile> TextFile::create()
{
    return std::shared_ptr<TextFile>(new TextFile);
}

std::shared_ptr<TextFile> TextFile::createDeferred(const QString &path)
{
    auto file = create();
    file->m_deferred = true;
    // Registered under its path, as a loaded file is, so opening it finds it.
    file->setPath(path);
    return file;
}

bool TextFile::ensureLoaded() const
{
    return !m_deferred || const_cast<TextFile *>(this)->loadDeferred();
}

bool TextFile::loadDeferred()
{
    m_deferred = false;
    const QString path = m_path;
    m_loadingDeferred = true;
    const bool loaded = load(path);
    m_loadingDeferred = false;
    syncHighlighting(true);
    if (loaded)
        return true;
    // Gone or unreadable since it was listed: the file stays empty, and
    // shows as deleted when it is.
    setOrphaned(!QFileInfo::exists(path));
    return false;
}

std::shared_ptr<TextFile> TextFile::find(const QString &path)
{
    TextFile *file = TextFileRegistry::instance().find(path);
    return file ? file->shared_from_this() : nullptr;
}

QList<TextFile *> TextFile::all()
{
    return TextFileRegistry::instance().files();
}

void TextFile::checkAllOnDisk()
{
    for (TextFile *file : TextFileRegistry::instance().files()) {
        if (!file->path().isEmpty())
            file->scheduleDiskCheck();
    }
}

bool TextFile::hasDiskChecksPending()
{
    return TextFileRegistry::instance().hasChecksPending();
}

TextFile::TextFile()
    : m_doc(new QTextDocument(this))
{
    m_doc->setDocumentLayout(new DocumentLayout(m_doc));
    m_doc->setUndoRedoEnabled(true);
    m_linkTimer = new QTimer(this);
    m_linkTimer->setSingleShot(true);
    m_linkTimer->setInterval(500);
    connect(m_linkTimer, &QTimer::timeout, this, &TextFile::checkLinks);

    // New files take their line ending and encoding from the settings.
    const QString eol = Settings::instance().text(key::lineEnding);
#ifdef Q_OS_WIN
    m_lineEnding = eol == QLatin1String("lf") ? LineEnding::LF : LineEnding::CRLF;
#else
    m_lineEnding = eol == QLatin1String("crlf") ? LineEnding::CRLF : LineEnding::LF;
#endif
    const QString newEncoding = encoding::canonical(Settings::instance().text(key::encoding));
    m_encoding = newEncoding.isEmpty() ? encoding::utf8 : newEncoding;
    m_indentation = defaultIndentation();
    m_validateLinks = Settings::instance().flag(key::validateLinks);
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString &changedKey) {
        if (changedKey == QLatin1String(key::tabWidth) || changedKey == QLatin1String(key::insertSpaces)
            || changedKey == QLatin1String(key::detectIndentation)) {
            // Guessing reads the whole text; do it now only if someone sees
            // the file, otherwise when a view is shown (applyPendingSettings).
            const bool seen = std::any_of(m_views.cbegin(), m_views.cend(),
                                          [](const DocumentTab *view) { return view->isVisible(); });
            if (!isLoading() && (seen || m_views.isEmpty()))
                refreshIndentation();
            else
                m_indentationStale = true;
        }
        if (changedKey == QLatin1String(key::validateLinks)) {
            m_validateLinks = Settings::instance().flag(key::validateLinks);
            if (!isLoading())
                checkLinks();
        }
    });

    m_highlighter = new Highlighter(this);
    m_highlighter->setTheme(theme::syntaxTheme());
    m_highlighter->attach(m_doc);
    m_highlighter->setVisibleLines([this] {
        QList<std::pair<int, int>> lines;
        for (const DocumentTab *view : std::as_const(m_views)) {
            const auto shown = view->visibleSourceLines();
            if (shown.first >= 0)
                lines.append(shown);
        }
        return lines;
    });
    connect(m_highlighter, &Highlighter::highlighted, this, &TextFile::highlighted);
    updateDefinition();

    // Text edits only: highlighter format changes do not emit contentsChange.
    connect(m_doc, &QTextDocument::contentsChange, this, [this] { ++m_changeSerial; });
    connect(m_doc, &QTextDocument::modificationChanged, this, &TextFile::modificationChanged);
    connect(m_doc, &QTextDocument::contentsChanged, this, &TextFile::contentsChanged);
    connect(m_doc, &QTextDocument::contentsChanged, this, &TextFile::scheduleLinkCheck);
    TextFileRegistry::instance().add(this);
}

TextFile::~TextFile()
{
    waitForSave(false);
    delete m_layouts; // (While the document it looks at is there.)
    m_layouts = nullptr;
    savePackLayouts();
    cancelLoad();
    cancelReload();
    TextFileRegistry::instance().remove(this);
}

void TextFile::addView(DocumentTab *view)
{
    if (!m_views.contains(view))
        m_views.append(view);
}

void TextFile::removeView(DocumentTab *view)
{
    m_views.removeAll(view);
}

void TextFile::setPath(const QString &path)
{
    if (m_path == path)
        return;
    m_path = path;
    if (m_layouts) // (Saved under this name, they have moved already: see save.)
        m_layouts->setFolder(layoutFolder());
    auto &registry = TextFileRegistry::instance();
    registry.rekey(this);
    registry.updateWatches();
    Q_EMIT pathChanged();
}

QString TextFile::contentFolder() const
{
    return m_pack ? m_pack->bundle() : m_path.isEmpty() ? QString() : QFileInfo(m_path).absolutePath();
}

QString TextFile::layoutFolder() const
{
    // (A pack not read yet has none: never a folder beside it.)
    return m_pack ? m_pack->bundle() : Pack::isPackPath(m_path) ? QString() : layouts::folderFor(m_path);
}

QString TextFile::linkedFile(const QString &path) const
{
    if (m_path.isEmpty() || QDir::isAbsolutePath(path))
        return path;
    if (m_pack) {
        const QString inside = QDir::cleanPath(m_pack->bundle() + u'/' + path);
        if (inside.startsWith(m_pack->bundle() + QStringLiteral("/assets/")) && QFileInfo::exists(inside))
            return inside;
    }
    return QFileInfo(m_path).absoluteDir().filePath(path);
}

// Another pack, or none, holds the document now: its layouts are there.
void TextFile::setPack(const std::shared_ptr<Pack> &pack)
{
    if (m_pack == pack)
        return;
    const std::shared_ptr<Pack> old = std::exchange(m_pack, pack); // (Until its layouts are written.)
    if (m_layouts)
        m_layouts->setFolder(layoutFolder());
}

void TextFile::savePackLayouts()
{
    if (!m_pack || m_pack->isFolderKept() || m_path.isEmpty() || m_save || m_orphaned || m_changedOnDisk)
        return;
    if (m_layouts)
        m_layouts->flush();
    if (!m_pack->layoutsChanged())
        return;
    // The job holds the pack, and so its folder, until it is written. (What
    // is opened again meanwhile reads the pack anew when it has changed.)
    QThreadPool::globalInstance()->start([pack = m_pack, path = m_path, disk = m_disk] {
        bool conflict = false;
        QString error;
        const auto bytes = pack->build(std::nullopt, {}, &error);
        if (bytes && saving::checkDisk(path, disk, conflict, error) && QFileInfo::exists(path)
            && writeFileSafely(path, *bytes, &error))
            pack->setSaved(std::nullopt);
    });
}

QString TextFile::notRegularFileError()
{
    return tr("This is not a regular file (a pipe or a device, for example), so it was not read.");
}

bool TextFile::load(const QString &path)
{
    waitForSave();
    cancelReload();
    m_deferred = false;
    QFile file;
    if (!openRegularFile(file, path, &m_error))
        return false;
    const std::optional<QByteArray> bytes = readWhole(file, &m_error);
    return bytes && applyBytes(path, *bytes, std::nullopt);
}

bool TextFile::reopenWithEncoding(const Encoding &encoding)
{
    waitForSave();
    ensureLoaded();
    if (m_path.isEmpty() || isModified()) {
        m_error = tr("Only a saved file without changes can be reopened.");
        return false;
    }
    cancelReload();
    QFile file;
    if (!openRegularFile(file, m_path, &m_error))
        return false;
    const std::optional<QByteArray> bytes = readWhole(file, &m_error);
    return bytes && applyBytes(m_path, *bytes, encoding);
}

// The text in a file's bytes, and its pack. One that is as it was read or
// saved stays the pack it is, with the layouts and prints not saved yet.
std::optional<QByteArray> TextFile::savedTextOf(const QString &path, const QByteArray &bytes, std::shared_ptr<Pack> &pack)
{
    if (m_pack && path == m_path && m_disk.known && hashOf(bytes) == m_disk.hash) {
        if (std::optional<QByteArray> text = m_pack->savedText()) {
            pack = m_pack;
            return text;
        }
    }
    return textOf(path, bytes, pack, &m_error);
}

// Never fails on bad bytes: undecodable input becomes U+FFFD.
// (A pack that is damaged does fail.)
bool TextFile::applyBytes(const QString &path, const QByteArray &bytes, const std::optional<Encoding> &encoding)
{
    std::shared_ptr<Pack> pack;
    const std::optional<QByteArray> text = savedTextOf(path, bytes, pack);
    if (!text)
        return false;
    load::Decoded decoded = load::decodeBytes(path, *text, encoding ? *encoding : encoding::detect(*text), false);
    decoded.disk.hash = hashOf(bytes);
    decoded.pack = std::move(pack);
    applyDecoded(path, decoded, false);
    return true;
}

void TextFile::applyDecoded(const QString &path, load::Decoded &decoded, bool documentBuilt)
{
    m_lineEnding = decoded.lineEnding;
    m_encoding = decoded.encoding;
    const bool otherFolder = m_pack != decoded.pack && m_path == path;
    setPack(decoded.pack);
    setPath(path);
    if (otherFolder)
        Q_EMIT pathChanged();
    m_disk = decoded.disk;
    setOrphaned(false);
    setChangedOnDisk(false);
    m_languageOverridden = false;
    updateDefinition(documentBuilt ? -1 : decoded.content.size());
    if (documentBuilt) {
        // The highlighter stays off: the first view that shows the source
        // colours the whole text at once (syncHighlighting()).
        m_highlighted = decoded.highlightable;
    } else {
        updateHighlighting(decoded.highlightable);
        m_doc->setPlainText(decoded.content);
    }
    m_doc->setModified(false);
    Q_EMIT contentReset();
    m_indentationOverridden = false;
    refreshIndentation();
    Q_EMIT formatChanged();
}

void TextFile::loadAsync(const QString &path)
{
    waitForSave();
    if (m_load)
        return;
    m_error.clear();
    if (!m_views.isEmpty() || !m_doc->isEmpty()) {
        // Not a fresh file: nobody may be told of half a document.
        const bool ok = load(path);
        QTimer::singleShot(0, this, [this, ok] { Q_EMIT loadFinished(ok); });
        return;
    }

    auto job = std::make_unique<load::Job>();
    job->path = path;
    job->detect = encoding::detectOptions();
    job->doc = m_doc;
    job->home = thread();
    // The document leaves this thread, with its layout (its child). Nothing
    // may hear of its changes meanwhile.
    m_highlighter->detach();
    m_linkTimer->stop();
    m_doc->setParent(nullptr);
    m_doc->blockSignals(true);
    m_doc->documentLayout()->blockSignals(true);
    job->thread = QThread::create([worker = job.get()] { load::run(*worker); });
    m_doc->moveToThread(job->thread);
    connect(job->thread, &QThread::finished, this, &TextFile::finishLoad, Qt::QueuedConnection);
    m_load = std::move(job);
    TextFileRegistry::instance().beginLoading(this, path);
    m_load->thread->start();
}

bool TextFile::isLoading() const
{
    return m_load != nullptr;
}

bool TextFile::isLoadingPath(const QString &path)
{
    return TextFileRegistry::instance().findLoading(path) != nullptr;
}

std::shared_ptr<TextFile> TextFile::findLoading(const QString &path)
{
    TextFile *file = TextFileRegistry::instance().findLoading(path);
    return file ? file->shared_from_this() : nullptr;
}

void TextFile::cancelLoad()
{
    if (!m_load)
        return;
    m_load->cancel = true;
    finishLoad();
}

void TextFile::finishLoad()
{
    if (!m_load)
        return;
    const std::unique_ptr<load::Job> job = std::move(m_load);
    job->thread->wait();
    delete job->thread;
    TextFileRegistry::instance().endLoading(this);

    // The document is back, and ours again.
    m_doc->setParent(this);
    const bool cancelled = job->cancel;
    const bool ok = job->ok && !cancelled;
    if (!ok)
        m_doc->clear();
    m_doc->setUndoRedoEnabled(true);
    m_doc->documentLayout()->blockSignals(false);
    m_doc->blockSignals(false);
    if (!ok) {
        m_error = cancelled ? tr("Loading was canceled.") : job->error;
        if (!cancelled)
            Q_EMIT loadFinished(false);
        return;
    }
    ++m_changeSerial;
    applyDecoded(job->path, job->decoded, true);
    // Nothing watched the file while it loaded.
    scheduleDiskCheck();
    Q_EMIT loadFinished(true);
}

void TextFile::loadBackup(const QString &path, const QString &content, const Encoding &encoding, LineEnding lineEnding,
                          const QString &packFolder)
{
    waitForSave();
    cancelReload();
    m_deferred = false;
    m_encoding = encoding;
    m_lineEnding = lineEnding;
    std::shared_ptr<Pack> pack;
    m_standIn = false;
    if (Pack::isPackPath(path)) {
        // As it was open; else as it is on disk; else (it is gone, or no pack
        // any more) an empty one: the text is what matters.
        pack = Pack::adopt(packFolder);
        QFile file;
        if (!pack && openRegularFile(file, path, nullptr)) {
            if (const std::optional<QByteArray> bytes = readWhole(file))
                pack = Pack::unpack(*bytes, nullptr);
        }
        if (!pack) {
            pack = Pack::create(QFileInfo(path).completeBaseName(), nullptr);
            m_standIn = true;
        }
    }
    setPack(pack);
    setPath(path);
    m_disk = {};
    if (!path.isEmpty()) {
        QFile file;
        if (openRegularFile(file, path, nullptr)) {
            if (const std::optional<QByteArray> bytes = readWhole(file); bytes && !m_standIn) {
                rememberDisk(*bytes);
            } else {
                // There, but unread (or its pictures are not in the pack that
                // would replace it).
                rememberDisk(QByteArray());
                forgetDiskContents();
            }
        }
    }
    m_languageOverridden = false;
    updateDefinition(content.size());
    updateHighlighting(canHighlight(content));
    m_doc->setPlainText(content);
    Q_EMIT contentReset();
    m_doc->setModified(true);
    m_indentationOverridden = false;
    refreshIndentation();
    Q_EMIT formatChanged();
    // A file deleted since the backup shows as such.
    scheduleDiskCheck();
}

void TextFile::updateHighlighting(bool highlightable)
{
    m_highlighted = highlightable;
    // Attached or detached before the text is set, so a highlighter that is
    // not wanted never sees it. In the application (slicing on) a file with
    // no view yet waits for the first one that shows the source
    // (syncHighlighting()): one shown only as Visual never loads its syntax
    // definition, which takes 72 ms for Markdown.
    const bool wanted = !m_loadingDeferred && wantsHighlighting() && !(m_views.isEmpty() && Highlighter::isSliced());
    if (wanted)
        m_highlighter->attach(m_doc);
    else
        m_highlighter->detach();
}

bool TextFile::isHighlighting() const
{
    return m_highlighter->document() != nullptr;
}

// Only the source view draws the colours: nothing else reads the
// highlighter's formats or block states. A file shown only by visual views
// opens without highlighting (a quarter of the time to open 1 MB).
bool TextFile::wantsHighlighting() const
{
    return m_highlighted
           && (m_views.isEmpty()
               || std::any_of(m_views.cbegin(), m_views.cend(), [](const DocumentTab *view) { return view->showsSource(); }));
}

void TextFile::syncHighlighting(bool afterPaint)
{
    // Never detached here: switching back and forth would colour the whole
    // text again each time, and edits keep an attached highlighter current.
    if (m_loadingDeferred || isHighlighting() || !wantsHighlighting())
        return;
    m_highlighter->attach(m_doc, afterPaint);
}

bool TextFile::isHighlightPending() const
{
    return m_highlighter->isPending();
}

void TextFile::setHighlightInSlices(bool on)
{
    Highlighter::setSliced(on);
}

void TextFile::rememberDisk(const QByteArray &bytes)
{
    m_disk = saving::baseline(m_path, bytes);
}

// A baseline that nothing on disk matches: a save asks before writing over it.
void TextFile::forgetDiskContents()
{
    m_disk.modified = QDateTime();
    m_disk.size = -1;
    m_disk.hash = QByteArrayLiteral("unread");
}

void TextFile::setDiskBaseline(const DiskState &state)
{
    m_disk = state;
    // (The pack there is as it was, but its pictures are not here.)
    if (m_standIn)
        forgetDiskContents();
}

bool TextFile::save(const QString &path, bool overwrite)
{
    takeCellText();
    if (m_save && path == m_path && !overwrite) {
        // This caller needs the result now and reports any error itself.
        queueSave(SaveMode::Manual);
        return waitForSave(false);
    }
    waitForSave();
    m_saveConflict = false;
    if (isLoading() || isLoadingPath(path)) {
        m_error = tr("The file is still loading.");
        return false;
    }
    ensureLoaded();
    cancelReload();
    const QString content = text();
    const auto encoded = saving::encode(content, m_lineEnding, m_encoding, m_error);
    if (!encoded)
        return false;
    if (Pack::isPackPath(path) && !m_pack) {
        m_error = tr("To make a pack of a document, use File > Pack into One File.");
        return false;
    }

    const QString target = keyFor(path);
    const bool renamed = m_path.isEmpty() || target != keyFor(m_path);
    // A separate model loaded directly (outside MainWindow) must not race
    // the registered owner's worker, even if its path has another spelling.
    const auto *owner = TextFileRegistry::instance().findByKey(target);
    if (owner && owner != this && (renamed || owner->isSaving())) {
        m_error = tr("The file is open in another tab. Close that tab first.");
        return false;
    }
    if (!renamed && !overwrite && !saving::checkDisk(path, m_disk, m_saveConflict, m_error)) {
        return false;
    }

    const bool unpacked = m_pack && !Pack::isPackPath(path);
    std::optional<QByteArray> bytes;
    if (unpacked) {
        if (!unpackTo(path, *encoded, overwrite))
            return false;
        bytes = *encoded;
    } else {
        if (m_pack && m_layouts)
            m_layouts->flush(); // (They go into it.)
        bytes = saving::fileBytes(m_pack, *encoded, content, m_error);
        if (!bytes)
            return false;
        if (saving::saveHook())
            saving::saveHook()(SaveStage::BeforeWrite);
        // (Making a pack takes a while: looked at again.)
        if (m_pack && !renamed && !overwrite && !saving::checkDisk(path, m_disk, m_saveConflict, m_error))
            return false;
        if (!writeFileSafely(path, *bytes, &m_error))
            return false;
        if (m_pack)
            m_pack->setSaved(*encoded);
    }

    if (renamed) {
        m_languageOverridden = false;
        if (!m_pack || unpacked)
            readingLayouts()->moveTo(layouts::folderFor(path));
        if (unpacked) {
            readingLayouts()->flush(); // (Copied from the pack while it is there.)
            m_pack.reset();
        }
        setPath(path);
        updateDefinition();
    }
    rememberDisk(*bytes);
    TextFileRegistry::instance().rearm(path);
    m_doc->setModified(false);
    setOrphaned(false);
    setChangedOnDisk(false);
    return true;
}

QStringList TextFile::replacedBySave(const QString &path) const
{
    if (!m_pack || Pack::isPackPath(path))
        return {};
    const QString from = m_pack->bundle() + QStringLiteral("/assets/");
    const QString to = QFileInfo(path).absolutePath() + QStringLiteral("/assets/");
    QStringList replaced = m_pack->assets(text());
    replaced.removeIf([&](const QString &name) {
        const QFileInfo there(to + name);
        if (!there.exists() && !there.isSymLink())
            return true;
        QFile mine;
        QFile other;
        return !there.isSymLink() && there.size() == QFileInfo(from + name).size() && openRegularFile(mine, from + name)
               && openRegularFile(other, to + name) && mine.readAll() == other.readAll();
    });
    return replaced;
}

// The pack's pictures beside the new file, then its text in it. The files
// they replace are replaced last, when all the rest is there: a save that
// fails leaves them, and takes back the pictures it added.
bool TextFile::unpackTo(const QString &path, const QByteArray &text, bool overwrite)
{
    const QStringList replaced = replacedBySave(path);
    if (!replaced.isEmpty() && !overwrite) {
        m_error = tr("There are other files where its pictures would go, in the folder assets.");
        return false;
    }
    const QString from = m_pack->bundle() + QStringLiteral("/assets/");
    const QString to = QFileInfo(path).absolutePath() + QStringLiteral("/assets/");
    const QStringList names = m_pack->assets(this->text());
    std::vector<std::pair<QString, std::unique_ptr<print::ReplacingFile>>> replacing;
    QStringList added;
    auto takeBack = qScopeGuard([&added] {
        for (const QString &file : std::as_const(added))
            QFile::remove(file);
    });
    for (const QString &name : names) {
        const QString target = to + name;
        if (QFileInfo::exists(target) && !replaced.contains(name))
            continue; // (There already, the same.)
        // Never through a link: the folder may be anyone's.
        for (QString step = QFileInfo(target).path(); step.size() >= to.size() - 1; step = QFileInfo(step).path()) {
            if (QFileInfo(step).isSymLink() || QFileInfo(step).isJunction()) {
                m_error = tr("%1 is a link to another place.").arg(QDir::toNativeSeparators(step));
                return false;
            }
        }
        QFile file;
        if (!openRegularFile(file, from + name, &m_error))
            return false;
        const std::optional<QByteArray> bytes = readWhole(file, &m_error);
        if (!bytes)
            return false;
        if (!QDir().mkpath(QFileInfo(target).path())) {
            m_error = tr("The folder %1 could not be made.").arg(QDir::toNativeSeparators(QFileInfo(target).path()));
            return false;
        }
        auto copy = std::make_unique<print::ReplacingFile>(target);
        if (!copy->open(&m_error))
            return false;
        auto *device = static_cast<QFileDevice *>(copy->device());
        if (device->write(*bytes) != bytes->size() || !device->flush()) {
            m_error = device->errorString();
            return false;
        }
        if (replaced.contains(name)) {
            replacing.emplace_back(name, std::move(copy));
            continue;
        }
        if (!copy->commit(&m_error))
            return false;
        added.append(target);
    }
    if (!writeFileSafely(path, text, &m_error))
        return false;
    takeBack.dismiss(); // (The text shows them.)
    if (saving::saveHook())
        saving::saveHook()(SaveStage::BeforeReplace);
    QStringList failed;
    QString why;
    for (const auto &[name, copy] : replacing) {
        if (!copy->commit(failed.isEmpty() ? &why : nullptr))
            failed.append(name);
    }
    if (failed.isEmpty())
        return true;
    m_error = tr("The text was written, but these pictures could not be replaced: %1. %2").arg(failed.join(QStringLiteral(", ")), why);
    return false;
}

void TextFile::setReadFaultForTests(bool fail)
{
    readFault = fail;
}

void TextFile::setSaveThresholdForTests(qsizetype size)
{
    saving::threshold = size > 0 ? size : largeSaveChars;
}

void TextFile::setSaveHook(std::function<void(SaveStage)> hook)
{
    saving::saveHook() = std::move(hook);
}

bool TextFile::matchesSnapshot() const
{
    return m_changeSerial == m_save->serial && m_encoding == m_save->codec && m_lineEnding == m_save->ending;
}

void TextFile::queueSave(SaveMode mode)
{
    if (matchesSnapshot()) {
        // Back at what is being written: nothing more to write.
        m_save->again.reset();
        return;
    }
    auto &again = m_save->again;
    // A timer must not turn a manual save into a quiet one.
    if (again && again->mode == SaveMode::Manual)
        mode = SaveMode::Manual;
    if (again && again->serial == m_changeSerial && again->codec == m_encoding && again->ending == m_lineEnding) {
        again->mode = mode;
        return;
    }
    again = saving::Queued{mode, m_changeSerial, rawText(), m_encoding, m_lineEnding};
}

bool TextFile::saveInBackground(DocumentTab *requester, SaveMode mode)
{
    takeCellText();
    if (m_save) {
        queueSave(mode);
        // A timer firing during a manual save must not hide its prompt.
        if (mode == SaveMode::Manual) {
            m_save->mode = mode;
            m_save->requester = requester;
        }
        return true;
    }
    // (A pack without its folder: save() says why it cannot be written.)
    if (isLoading() || m_path.isEmpty() || !ensureLoaded() || (Pack::isPackPath(m_path) && !m_pack)
        || (m_doc->characterCount() - 1 < saving::threshold && m_disk.size < saving::threshold)
        || !TextFileRegistry::instance().canStartSave(this))
        return false;

    // A reload only reads its own copy. Discard the result without waiting
    // for a slow read to return on the window thread.
    if (m_reload)
        m_reload->cancel = true;
    m_saveConflict = false;
    startSave(requester, mode);
    Q_EMIT savingChanged();
    return true;
}

void TextFile::startSave(DocumentTab *requester, SaveMode mode)
{
    startSave(requester, saving::Queued{mode, m_changeSerial, rawText(), m_encoding, m_lineEnding});
}

void TextFile::startSave(DocumentTab *requester, saving::Queued &&queued)
{
    static quint64 lastId = 0;
    auto job = std::make_unique<saving::Job>();
    job->id = ++lastId;
    job->requester = requester;
    job->mode = queued.mode;
    job->serial = queued.serial;
    job->path = m_path;
    job->codec = queued.codec;
    job->ending = queued.ending;
    job->expected = m_disk;
    job->pack = m_pack;
    if (m_pack && m_layouts)
        m_layouts->flush(); // (They go into it.)
    job->raw = std::move(queued.raw);
    job->hook = saving::saveHook();
    job->thread = QThread::create([worker = job.get()] { saving::run(*worker); });
    // A synchronous wait can leave an old finished signal in the queue.
    connect(job->thread, &QThread::finished, this, [this, id = job->id] {
        if (m_save && m_save->id == id)
            finishSave(true);
    }, Qt::QueuedConnection);
    m_save = std::move(job);
    m_save->thread->start();
}

bool TextFile::waitForSave(bool reportFailure)
{
    bool ok = true;
    while (m_save)
        ok = finishSave(reportFailure);
    return ok;
}

bool TextFile::finishSave(bool reportFailure)
{
    m_save->thread->wait();
    delete m_save->thread;
    const bool changed = !matchesSnapshot();
    const auto job = std::move(m_save);
    m_saveConflict = job->conflict;
    if (job->ok) {
        m_disk = job->disk;
        TextFileRegistry::instance().rearm(m_path);
        if (changed && m_doc->isModified()) {
            // Qt still takes the undo position of the save before this one
            // for the clean one: undone back to it, the text would pass for
            // saved while the disk holds what was just written. No position
            // on the stack is the clean one now.
            const QSignalBlocker quiet(m_doc);
            m_doc->setModified(false);
        }
        // Undo during a save may have returned to the old clean position.
        m_doc->setModified(changed);
        setOrphaned(false);
        setChangedOnDisk(false);
        if (changed && job->again) {
            // (The text may have moved on since: it stays modified then.)
            startSave(job->requester, std::move(*job->again));
            return true;
        }
    } else {
        m_error = job->error;
    }
    // A notification could have arrived before the new baseline was ready.
    scheduleDiskCheck();
    Q_EMIT savingChanged();
    if (!job->ok && reportFailure) {
        DocumentTab *tab = job->requester;
        if (!m_views.contains(tab))
            tab = m_views.value(0);
        Q_EMIT saveFailed(tab, job->mode == SaveMode::Automatic);
    }
    return job->ok;
}

void TextFile::applyRevertedContent(QString content, LineEnding lineEnding, const DiskState &disk, bool appendOnly,
                                    const std::shared_ptr<Pack> &pack, bool automatic)
{
    // (Before the pictures may change what is on the screen.)
    if (automatic)
        Q_EMIT reloadStarting(appendOnly);
    if (m_pack != pack) {
        // First: the text is shown with its own pictures.
        setPack(pack);
        Q_EMIT pathChanged();
    }
    bool grew = appendOnly;
    if (appendOnly) {
        if (!content.isEmpty()) {
            QTextCursor cursor(m_doc);
            cursor.beginEditBlock();
            cursor.movePosition(QTextCursor::End);
            cursor.insertText(content);
            cursor.endEditBlock();
        }
    } else {
        grew = replaceText(content);
    }
    m_doc->setModified(false);
    m_disk = disk;
    m_saveConflict = false;
    setOrphaned(false);
    setChangedOnDisk(false);
    if (lineEnding != m_lineEnding) {
        m_lineEnding = lineEnding;
        Q_EMIT formatChanged();
    }
    if (automatic)
        Q_EMIT reloaded(grew);
}

void TextFile::cancelReload()
{
    if (!m_reload)
        return;
    m_reload->cancel = true;
    finishReload();
}

void TextFile::finishReload()
{
    if (!m_reload)
        return;
    const std::unique_ptr<reload::Job> job = std::move(m_reload);
    job->thread->wait();
    delete job->thread;

    if (job->cancel || !job->ok || m_path != job->path)
        return;

    const reload::Result &result = job->result;
    if (linkChanged(result.disk)) {
        setChangedOnDisk(true);
        return;
    }
    if (result.unchanged) {
        if (m_disk.known && m_disk.hash == job->expectedDisk.hash) {
            m_disk.modified = result.disk.modified;
            m_disk.size = result.disk.size;
            setChangedOnDisk(false);
        }
        return;
    }

    // Drop the result if the document or its baseline changed meanwhile, and
    // let the next disk check redo it.
    if (m_changeSerial != job->expectedSerial || m_encoding != job->encoding || m_disk.hash != job->expectedDisk.hash) {
        scheduleDiskCheck();
        return;
    }
    // Never reload over unsaved changes; saving will report the conflict.
    if (isModified()) {
        setChangedOnDisk(true);
        return;
    }
    // (No pack any more, or half written yet: looked at again when it changes.)
    if (result.failed) {
        setChangedOnDisk(true);
        return;
    }
    if (!result.decoded || (result.appendOnly && m_lineEnding != job->expectedLineEnding)) {
        scheduleDiskCheck();
        return;
    }
    applyRevertedContent(std::move(job->result.content), result.lineEnding, result.disk, result.appendOnly,
                         result.pack, true);

    const QFileInfo after(m_path);
    if (after.exists() && (after.lastModified() != result.disk.modified || after.size() != result.disk.size))
        scheduleDiskCheck();
}

// Whether the path became a link, stopped being one or points elsewhere
// since it was opened or saved. Never taken up quietly, whatever the bytes
// behind it: the next save would write to another file than the one opened.
// Saving reports it, and reverting takes it up.
bool TextFile::linkChanged(const DiskState &now) const
{
    return m_disk.known && (m_disk.isSymLink != now.isSymLink || m_disk.symLinkTarget != now.symLinkTarget);
}

bool TextFile::revert()
{
    waitForSave();
    ensureLoaded();
    cancelReload();
    if (m_path.isEmpty()) {
        m_error = tr("An untitled file has nothing to revert to.");
        return false;
    }
    const QFileInfo before(m_path);
    DiskState disk;
    disk.known = true;
    disk.modified = before.lastModified();
    disk.size = before.size();
    recordLinkState(before, disk);

    QFile file;
    if (!openRegularFile(file, m_path, &m_error))
        return false;
    const std::optional<QByteArray> whole = readWhole(file, &m_error);
    if (!whole)
        return false;
    const QByteArray &bytes = *whole;
    disk.hash = hashOf(bytes);
    std::shared_ptr<Pack> pack;
    const std::optional<QByteArray> text = savedTextOf(m_path, bytes, pack);
    if (!text)
        return false;
    QString content = encoding::decode(*text, m_encoding);
    LineEnding lineEnding;
    normalizeLineEndings(content, lineEnding);
    applyRevertedContent(std::move(content), lineEnding, disk, false, pack, false);
    return true;
}

bool TextFile::replaceText(const QString &content)
{
    // Like VS Code's ModelService.updateModel: replace only what differs, as
    // one undo step, so carets and scroll positions outside it stay put.
    const QString old = text();
    if (old == content)
        return false;
    const qsizetype common = std::min(old.size(), content.size());
    qsizetype prefix = 0;
    while (prefix < common && old.at(prefix) == content.at(prefix))
        ++prefix;
    if (prefix > 0 && old.at(prefix - 1).isHighSurrogate())
        --prefix;
    qsizetype suffix = 0;
    while (suffix < common - prefix && old.at(old.size() - 1 - suffix) == content.at(content.size() - 1 - suffix))
        ++suffix;
    if (suffix > 0 && old.at(old.size() - suffix).isLowSurrogate())
        --suffix;
    QTextCursor cursor(m_doc);
    cursor.beginEditBlock();
    cursor.setPosition(int(prefix));
    cursor.setPosition(int(old.size() - suffix), QTextCursor::KeepAnchor);
    cursor.insertText(content.mid(prefix, content.size() - prefix - suffix));
    cursor.endEditBlock();
    // A program that writes the whole file again may have ended the old text
    // otherwise (a line break, a last line half written).
    qsizetype lastLine = old.size();
    while (lastLine > 0 && old.at(lastLine - 1).isSpace())
        --lastLine;
    while (lastLine > 0 && old.at(lastLine - 1) != u'\n')
        --lastLine;
    return content.size() > old.size() && prefix >= lastLine;
}

void TextFile::scheduleDiskCheck()
{
    if (!m_path.isEmpty())
        TextFileRegistry::instance().scheduleCheck(this);
}

void TextFile::checkDisk()
{
    auto &registry = TextFileRegistry::instance();
    registry.cancelCheck(this);
    if (m_path.isEmpty())
        return;
    // Watch first, then look, so a change in between is not missed.
    registry.updateWatches();
    compareWithDisk();
}

void TextFile::compareWithDisk()
{
    if (m_path.isEmpty() || m_reload || m_save)
        return;
    m_lastDiskCheck = now();
    const QFileInfo info(m_path);
    if (!info.exists()) {
        setOrphaned(true);
        return;
    }
    setOrphaned(false);
    if (!m_disk.known)
        return;
    // A link put in the file's place can match it in size and time.
    DiskState link;
    recordLinkState(info, link);
    if (linkChanged(link)) {
        setChangedOnDisk(true);
        return;
    }
    if (info.lastModified() == m_disk.modified && info.size() == m_disk.size)
        return;

    if (info.size() >= largeLoadBytes || m_pack) {
        auto job = std::make_unique<reload::Job>();
        job->path = m_path;
        job->encoding = m_encoding;
        job->expectedLineEnding = m_lineEnding;
        job->expectedDisk = m_disk;
        job->expectedSerial = m_changeSerial;
        job->skipDecode = isModified();
        reload::Job *raw = job.get();
        static quint64 lastId = 0;
        job->id = ++lastId;
        job->thread = QThread::create([raw] { reload::run(*raw); });
        // A reload cancelled and waited for leaves its finished signal in
        // the queue: it must not wait, on the window thread, for the next.
        connect(job->thread, &QThread::finished, this, [this, id = job->id] {
            if (m_reload && m_reload->id == id)
                finishReload();
        }, Qt::QueuedConnection);
        m_reload = std::move(job);
        m_reload->thread->start();
        return;
    }

    DiskState beforeDisk;
    beforeDisk.known = true;
    beforeDisk.modified = info.lastModified();
    beforeDisk.size = info.size();
    recordLinkState(info, beforeDisk);

    QFile file;
    if (!openRegularFile(file, m_path, nullptr))
        return;
    const std::optional<QByteArray> whole = readWhole(file);
    if (!whole)
        return;
    const QByteArray &bytes = *whole;
    const reload::Result result = reload::processBytes(m_path, bytes, beforeDisk, m_disk, m_encoding, m_lineEnding, isModified());
    if (linkChanged(result.disk)) {
        setChangedOnDisk(true);
        return;
    }
    if (result.unchanged) {
        // Touched, not changed.
        m_disk.modified = result.disk.modified;
        m_disk.size = result.disk.size;
        setChangedOnDisk(false);
        return;
    }
    // Never reload over unsaved changes; saving will report the conflict.
    if (isModified()) {
        setChangedOnDisk(true);
        return;
    }
    applyRevertedContent(std::move(result.content), result.lineEnding, result.disk, result.appendOnly,
                         result.pack, true);
}

void TextFile::setOrphaned(bool orphaned)
{
    if (m_orphaned == orphaned)
        return;
    m_orphaned = orphaned;
    Q_EMIT diskStateChanged();
}

void TextFile::setChangedOnDisk(bool changed)
{
    if (m_changedOnDisk == changed)
        return;
    m_changedOnDisk = changed;
    Q_EMIT diskStateChanged();
}

void TextFile::setLineEnding(LineEnding lineEnding)
{
    ensureLoaded();
    if (m_lineEnding == lineEnding)
        return;
    m_lineEnding = lineEnding;
    m_doc->setModified(true);
    Q_EMIT formatChanged();
}

void TextFile::setEncoding(const Encoding &encoding)
{
    ensureLoaded();
    if (m_encoding == encoding)
        return;
    m_encoding = encoding;
    m_doc->setModified(true);
    Q_EMIT formatChanged();
}

indentation::Settings TextFile::defaultIndentation() const
{
    const Settings &s = Settings::instance();
    return {std::max(1, s.number(key::tabWidth)), s.flag(key::insertSpaces)};
}

void TextFile::setEffectiveIndentation(const indentation::Settings &indentation)
{
    if (m_indentation == indentation)
        return;
    m_indentation = indentation;
    Q_EMIT indentationChanged();
}

void TextFile::applyPendingSettings()
{
    if (m_indentationStale)
        refreshIndentation();
}

void TextFile::refreshIndentation()
{
    m_indentationStale = false;
    if (m_indentationOverridden)
        return;
    const indentation::Settings defaults = defaultIndentation();
    setEffectiveIndentation(Settings::instance().flag(key::detectIndentation)
                                ? indentation::guess(m_doc, defaults.tabSize, defaults.insertSpaces)
                                : defaults);
}

void TextFile::setIndentation(const indentation::Settings &indentation)
{
    ensureLoaded();
    m_indentationOverridden = true;
    setEffectiveIndentation({std::max(1, indentation.tabSize), indentation.insertSpaces});
}

void TextFile::detectIndentation()
{
    ensureLoaded();
    m_indentationOverridden = false;
    const indentation::Settings defaults = defaultIndentation();
    setEffectiveIndentation(indentation::guess(m_doc, defaults.tabSize, defaults.insertSpaces));
}

void TextFile::convertIndentation(bool toSpaces)
{
    ensureLoaded();
    indentation::convert(m_doc, m_indentation.tabSize, toSpaces);
    setIndentation({m_indentation.tabSize, toSpaces});
}

QString TextFile::definitionName() const
{
    const auto def = m_highlighter->definition();
    return def.isValid() ? def.name() : QString();
}

void TextFile::setLanguage(const QString &definitionName)
{
    ensureLoaded();
    m_languageOverridden = true;
    m_languageOverride = definitionName;
    updateDefinition();
}

QString TextFile::displayName() const
{
    return m_path.isEmpty() ? tr("Untitled") : QFileInfo(m_path).fileName();
}

void TextFile::takeCellText()
{
    for (DocumentTab *view : views())
        view->takeCellText();
}

bool TextFile::isModified() const
{
    return !isLoading() && m_doc->isModified();
}

bool TextFile::isMarkdown() const
{
    return m_highlighter->definition().name() == QLatin1String("Markdown");
}

folding::DiagramLanguage TextFile::diagram() const
{
    if (!m_diagramFits)
        return folding::DiagramLanguage::None;
    // (KSyntaxHighlighting's names.)
    const QString name = m_highlighter->definition().name();
    return name == QLatin1String("Mermaid") ? folding::DiagramLanguage::Mermaid
           : name == QLatin1String("dot")   ? folding::DiagramLanguage::Graphviz
                                            : folding::DiagramLanguage::None;
}

QString TextFile::languageName() const
{
    const auto def = m_highlighter->definition();
    return def.isValid() ? def.translatedName() : tr("Plain Text");
}

QString TextFile::text() const
{
    QString text = rawText();
    text.replace(QChar::ParagraphSeparator, u'\n');
    return text;
}

QString TextFile::rawText() const
{
    ensureLoaded();
    if (isLoading())
        return {};
    // toPlainText() would turn non-breaking spaces into spaces.
    return m_doc->toRawText();
}

MarkdownModel *TextFile::markdownModel()
{
    if (!m_model) {
        m_model = new MarkdownModel(m_doc);
        m_model->setDiagram(diagram());
    }
    return m_model;
}

BareAlgorithms *TextFile::bareAlgorithms()
{
    if (!m_bareAlgorithms)
        m_bareAlgorithms = new BareAlgorithms(m_doc, this);
    return m_bareAlgorithms;
}

ReadingLayouts *TextFile::readingLayouts()
{
    if (!m_layouts) {
        m_layouts = new ReadingLayouts(this);
        m_layouts->setFolder(layoutFolder());
        m_layouts->setFigureCounts([this]() -> std::optional<FigureIndex> {
            // (Not while a change waits to be parsed: a picture could seem gone.)
            if (!m_model || m_model->hasPendingEdits() || m_model->diagram() != folding::DiagramLanguage::None)
                return std::nullopt;
            return FigureIndex(m_model->parsedBlocks());
        });
        // A pack that cannot be written: said at the first change, not once
        // it is closed (see savePackLayouts).
        connect(m_layouts, &ReadingLayouts::changed, this, [this] {
            if (m_pack && !m_toldPackReadOnly && !m_path.isEmpty() && !m_layouts->isSaved()
                && QFileInfo::exists(m_path) && !QFileInfo(m_path).isWritable()) {
                m_toldPackReadOnly = true;
                Q_EMIT m_layouts->couldNotSave(tr("%1 can only be read.").arg(displayName()));
            }
        });
    }
    return m_layouts;
}

void TextFile::updateDefinition(qsizetype chars)
{
    // Its picture would be only an error, for the price of laying the whole
    // text out again at each edit. (Characters, not bytes: near enough here.)
    m_diagramFits = (chars < 0 ? m_doc->characterCount() - 1 : chars) <= RenderedBlock::diagramMaxBytes;
    // New documents are plain text unless "Open new files as" says Markdown
    // (the old app's behaviour).
    auto &repository = theme::syntaxRepository();
    const bool markdownByDefault = Settings::instance().text(key::newFileLanguage) == QLatin1String("markdown");
    const QString name = m_pack ? m_pack->languageName() : m_path;
    const auto def = m_languageOverridden ? (m_languageOverride.isEmpty() ? KSyntaxHighlighting::Definition()
                                                                          : repository.definitionForName(m_languageOverride))
                     : m_path.isEmpty() ? (markdownByDefault ? repository.definitionForName(QStringLiteral("Markdown"))
                                                           : KSyntaxHighlighting::Definition())
                     // (Graphviz's other extension, which its definition does not name.)
                     : name.endsWith(QLatin1String(".gv"), Qt::CaseInsensitive)
                         ? repository.definitionForName(QStringLiteral("dot"))
                         : repository.definitionForFileName(name);
    m_highlighter->setDefinition(def);
    if (m_model && hasVisualView())
        m_model->setDiagram(diagram());
    // Views drop their visual halves first; then nothing uses the parser.
    Q_EMIT definitionChanged();
    if (!hasVisualView() && m_model) {
        delete m_model;
        m_model = nullptr;
    }
    scheduleLinkCheck();
    Q_EMIT formatChanged();
}

void TextFile::scheduleLinkCheck()
{
    if (m_validateLinks && isMarkdown())
        m_linkTimer->start();
    else if (!m_diagnostics.isEmpty())
        checkLinks();
}

void TextFile::checkLinks()
{
    m_linkTimer->stop();
    if (m_validateLinks && isMarkdown())
        m_diagnostics = brokenLinks();
    else
        m_diagnostics.clear();
    Q_EMIT diagnosticsChanged();
}

namespace {

// The heading anchors of a linked Markdown file. The check runs half a second
// after each edit, so files are only read again when they change on disk.
QStringList anchorsOfFile(const QFileInfo &info)
{
    struct Entry
    {
        QDateTime modified;
        qint64 size = -1;
        QStringList anchors;
    };
    static QHash<QString, Entry> cache;
    const QString path = info.absoluteFilePath();
    const QDateTime modified = info.lastModified();
    const qint64 size = info.size();
    const auto it = cache.constFind(path);
    if (it != cache.constEnd() && it->modified == modified && it->size == size)
        return it->anchors;
    QFile f;
    QString content;
    if (size <= 8 * 1024 * 1024 && openRegularFile(f, path, nullptr))
        content = QString::fromUtf8(f.readAll());
    // Bounded: links to many files over a long session.
    if (cache.size() >= 256)
        cache.clear();
    Entry entry{modified, size, md::anchorsOf(content)};
    cache.insert(path, entry);
    return entry.anchors;
}

} // namespace

QList<TextView::Diagnostic> TextFile::brokenLinks() const
{
    static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]+:"));
    static const QRegularExpression lineAnchor(QStringLiteral("^L\\d+"), QRegularExpression::CaseInsensitiveOption);
    const auto decode = [](const QString &s) { return QUrl::fromPercentEncoding(s.toUtf8()); };

    const QString content = text();
    QStringList ownAnchors;
    bool ownLoaded = false;
    QList<TextView::Diagnostic> found;

    for (const md::LinkTarget &target : md::linkTargets(content)) {
        const QString &dest = target.dest;
        if (dest.isEmpty() || scheme.match(dest).hasMatch())
            continue;
        QString path = dest.section(u'#', 0, 0);
        const QString fragment = decode(dest.contains(u'#') ? dest.section(u'#', 1) : QString()).toLower();
        path = decode(path.section(u'?', 0, 0));
        const auto report = [&] {
            found.append({target.start, target.end, tr("Link target not found: %1").arg(dest)});
        };

        if (path.isEmpty()) {
            if (fragment.isEmpty() || lineAnchor.match(fragment, 0).hasMatch())
                continue;
            if (!ownLoaded) {
                ownAnchors = md::anchorsOf(content);
                ownLoaded = true;
            }
            if (!ownAnchors.contains(fragment))
                report();
            continue;
        }
        // "/x" is relative to a workspace root, which this app doesn't have;
        // "\\host\share" is on another machine, never touched for a check.
        if (path.startsWith(u'/') || md::isNetworkPath(path) || md::mayNameOtherMachine(dest))
            continue;
        const QString file = QDir::isAbsolutePath(path) ? path : (m_path.isEmpty() ? QString() : linkedFile(path));
        if (file.isEmpty())
            continue;
        const QFileInfo info(file);
        if (!info.exists()) {
            report();
            continue;
        }
        const QString suffix = info.suffix().toLower();
        if (fragment.isEmpty() || lineAnchor.match(fragment, 0).hasMatch() || !info.isFile()
            || (suffix != QLatin1String("md") && suffix != QLatin1String("markdown") && suffix != QLatin1String("mdown")
                && suffix != QLatin1String("mkd")))
            continue;
        if (!anchorsOfFile(info).contains(fragment))
            report();
    }
    return found;
}

bool openRegularFile(QFile &file, const QString &path, QString *error)
{
    return openRegularFileHere(file, path, error);
}

} // namespace vn
