// Lays TeX math out as shapes (outlines of its glyphs, its rules), which the
// app draws at any size without losing sharpness. Uses MicroTeX when
// available; otherwise the shapes are the TeX source in an italic serif face,
// so the text stays readable.
//
// MicroTeX never runs in the app itself. It was not written for formulas
// from strangers: one in eight random formulas crashes it, some by writing
// to memory that is not its own, others run or grow without end. So the app
// starts itself a second time as a worker ("visnotepad --math-worker"),
// which does nothing but turn formulas into shapes, and asks it over a pipe.
// A worker that crashes, takes too long or answers nonsense is killed and
// started again, and the formula is shown as its source text. Its answers
// are plain lists of numbers, each checked before the app uses it.
#pragma once

#include <QColor>
#include <QImage>
#include <QList>
#include <QObject>
#include <QPainterPath>
#include <QSet>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>

class QPainter;
class QProcess;

namespace vn::math {

// The size, in pixels, a formula is laid out at; it is drawn scaled from it.
inline constexpr qreal layoutPixelSize = 100;

// A formula as filled shapes, in pixels at layoutPixelSize, with the left end
// of its baseline at (0, 0).
struct Formula
{
    struct Shape
    {
        QPainterPath path;
        QRgb color = 0;
        // In the colour of the text around it (the formula's own colour),
        // not one the formula names.
        bool textColor = true;
    };
    QList<Shape> shapes;
    qreal width = 0;
    qreal ascent = 0; // Above the baseline.
    qreal depth = 0; // Below it.
    // Shown as its source text: MicroTeX could not lay it out.
    bool fellBack = false;
    // Waiting for the worker to draw it: draw() paints a quiet placeholder.
    bool pending = false;

    // Lazy unique ID for the screen bitmap cache (reset on copy/move).
    struct CacheId
    {
        mutable std::atomic<uint64_t> value{0};
        CacheId() = default;
        CacheId(const CacheId &) {}
        CacheId(CacheId &&) noexcept {}
        CacheId &operator=(const CacheId &)
        {
            value.store(0, std::memory_order_relaxed);
            return *this;
        }
        CacheId &operator=(CacheId &&) noexcept
        {
            value.store(0, std::memory_order_relaxed);
            return *this;
        }
    } cacheId;

    qreal height() const { return ascent + depth; }
    // Path elements in all shapes: what drawing it costs.
    qsizetype elements() const;
    // Draws it `scale` times the size it was laid out at, the left end of its
    // baseline at `origin` (cached as a bitmap on raster/screen devices).
    void draw(QPainter &painter, const QPointF &origin, qreal scale, const QColor &text) const;
    // Draws vector paths directly without using the bitmap cache.
    void drawDirect(QPainter &painter, const QPointF &origin, qreal scale, const QColor &text) const;
};

// Starts the worker now, if it is not running, without waiting for it, so
// the first formula of a document with math does not wait for it to come up.
// Does nothing without a worker program.
void prepareWorker();

// Tells views and print dialogs when background math requests finish.
class Notifier : public QObject
{
    Q_OBJECT

public:
    static Notifier &instance();

Q_SIGNALS:
    // Emitted with the cache keys ("i|<tex>" or "d|<tex>") that just settled
    // (drawn or permanently refused/failed).
    void ready(const QStringList &keys);
    // Emitted when no math requests remain queued or in flight.
    void settled();
    // Emitted when forgetWorkerFailures() clears worker failure state so
    // callers holding a formula cache drop entries made under that state.
    void failuresForgotten();

private:
    using QObject::QObject;
};

struct RequestResult
{
    std::shared_ptr<const Formula> formula;
    // Hold while the caller still wants this pending formula; once every
    // holder drops it and the grace period elapses, the request is cancelled.
    std::shared_ptr<void> wanted;
    // Cache key ("i|<tex>" or "d|<tex>").
    QString key;
    // True if the formula is still queued or running (formula is a placeholder).
    bool pending = false;
    // True if formula is a final result worth storing in a formula cache.
    bool cacheable = true;
};

// Asks the worker to lay out `tex` without blocking the calling thread.
// Always returns immediately: either a final fallback/refused Formula
// (pending == false) or a placeholder Formula (pending == true) whose request
// is de-duplicated by key and delivered via `onComplete` and Notifier::ready.
RequestResult requestAsync(const QString &tex, bool display, bool highPriority = false,
                           std::function<void(std::shared_ptr<const Formula>, bool cacheable)> onComplete = {});

// Moves any queued requests for `keys` ahead of background requests (used when
// visible rows paint).
void prioritize(const QSet<QString> &keys);

// Number of queued and in-flight math requests, and how many were dropped
// because nobody wanted them any more.
int pendingCount();
int cancelledCount();

// How long a formula nobody wants any more stays queued or running before it
// is dropped (default 300 ms). For tests.
void setAbandonedGraceMs(int ms);

// Processes events until no math requests remain queued or in flight, or
// `timeoutMs` elapses. Returns true if math settled in time. For tests.
bool waitForSettled(int timeoutMs = 30'000);

// Drops all queued and in-flight math requests (e.g. on application quit).
void cancelAll();

// Screen bitmap cache controls and counters (for tests and memory pressure).
void setBitmapCacheEnabled(bool enabled);
void clearBitmapCache();
int bitmapCacheHits();
int bitmapCacheMisses();
int bitmapCacheCostKiB();

// The formula's shapes; never empty for non-empty input (source text when
// MicroTeX cannot draw it). Asks the worker every time: cache the result.
std::shared_ptr<const Formula> layout(const QString &tex, bool display);

struct Style
{
    qreal pixelSize = 16;
    QColor color = Qt::black;
    qreal devicePixelRatio = 1;
    bool display = false;
};

// A picture of the formula at `style`, with a pixel of clear space around
// it; never null for non-empty input.
QImage toImage(const Formula &formula, const Style &style);

// toImage(*layout(tex, style.display), style).
QImage render(const QString &tex, const Style &style);

// The row of a picture from toImage() that the formula's baseline is on, in
// device pixels from the top (the bottom edge for any other picture).
int baselineRow(const QImage &picture);

// Prepends \newcommand definitions for the user's macros from Settings.
QString withMacros(const QString &tex);

// The program started as the worker (with "--math-worker"): the app's own
// executable, which main() names. Tests name it through VN_MATH_WORKER or
// this call. With none, formulas are shown as source text.
void setWorkerProgram(const QString &program);

// What "visnotepad --math-worker" runs: answers the formulas on standard
// input until it is closed. Never returns.
[[noreturn]] void runWorker(int &argc, char **argv);

// Takes the user's files, writing and the network from the calling
// process, for good (the worker does this once MicroTeX has started).
// Returns which locks hold: 1 the file system (Linux Landlock; on Windows
// the AppContainer of confineWorkerProcess(): only fonts, Windows' and the
// app's own files can be read), 2 sockets (seccomp) or, on Windows, the
// network (that AppContainer, which is given none), 4 writing (Windows:
// low integrity, also outside the AppContainer), 8 new processes (Windows:
// a job of one process); 0 on systems without them. For tests and the
// worker.
int lockDownWorker();

// Has `process` (the worker, or a test standing in for it) start the way
// the worker does: on Windows in an AppContainer that can read nothing of
// the user's, reach no network and start no process, which is let read
// the program, the libraries this process has loaded and MicroTeX's
// resources. Nothing elsewhere. For tests and the worker.
void confineWorkerProcess(QProcess &process);

#ifdef Q_OS_WIN
// Whether `capability` is the one Windows gives the AppContainer `container`
// by itself, because a packaged app (the Microsoft Store's) made it. Both are
// SIDs. For tests and the worker.
bool isOwnPackageCapability(void *capability, void *container);
#endif

// Whether the last layout() had to show source text, how many times a
// worker was started, and whether the last one started in its
// AppContainer (Windows); for tests.
bool lastRenderFellBack();
int workerStarts();
bool workerContained();
// How long, in milliseconds, the worker may take for the next formula: less
// after each formula that ran out of time, more again after each drawn in
// its time. For tests.
int formulaTimeLimitMs();
// Forgets the formulas the worker failed on and the time they cost: the next
// gets the whole time a formula may take, and is tried again. For tests,
// which run formulas that run out of time on purpose.
void forgetWorkerFailures();
// Stops the running worker process, if any (for tests).
void stopWorker();

} // namespace vn::math
