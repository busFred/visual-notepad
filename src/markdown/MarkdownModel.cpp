#include "MarkdownModel.h"

#include "../Settings.h"

#include <QFutureWatcher>
#include <QPromise>
#include <QTextBlock>
#include <QTextDocument>
#include <QThreadPool>

#include <algorithm>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace vn {

namespace {

// Gives memory freed by a large parse back to the system. glibc keeps what
// is freed in each thread's arena for later; the text copies, the trees and
// the old blocks of a parse of a 10 MB document come to some 100 MB, which
// would stay with the process. Takes a few milliseconds; worker threads only.
void releaseFreedMemory()
{
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
}

// Edits over more lines than this (pastes, replace all, reloads) mark the
// spans unusable instead: the next read reparses, as one big edit costs a
// parse anyway.
constexpr int maxShiftedLines = 2000;

// Settings that change what core::blocks returns (see options()); the other
// markdown/ settings that affect rendering only need new renders.
bool affectsParse(const QString &key)
{
    return key == QLatin1String(key::breaks) || key == QLatin1String(key::linkify)
        || key == QLatin1String(key::typographer) || key == QLatin1String(key::renderMath)
        || key == QLatin1String(key::frontMatter);
}

bool affectsRendering(const QString &key)
{
    return key == QLatin1String(key::textFontFamily) || key == QLatin1String(key::textFontSize)
        || key == QLatin1String(key::textLineHeight) || key == QLatin1String(key::lineSpacing)
        || key == QLatin1String(key::mathMacros) || key == QLatin1String(key::mermaidTheme) || key == QLatin1String(key::diagramFontSize);
}

std::shared_ptr<const core::Document> shared(rust::Box<core::Document> document)
{
    return std::shared_ptr<const core::Document>(document.into_raw(), [](const core::Document *d) {
        (void)rust::Box<core::Document>::from_raw(const_cast<core::Document *>(d));
    });
}

// The blocks of a document's text (from QTextDocument::toRawText); given the
// parse of an earlier version, only the blocks around the edits are parsed
// again (when that gives the same blocks). Only values, no Qt objects: also
// runs on a worker thread.
std::shared_ptr<const core::Document> parseText(QString text, const core::RenderOptions &options,
                                                const std::shared_ptr<const core::Document> &previous)
{
    text.replace(QChar::ParagraphSeparator, u'\n');
    const QByteArray utf8 = text.toUtf8();
    // Twice the size of the UTF-8: gone before the parse (the core keeps a
    // copy of the text too).
    text = QString();
    const rust::Str markdown(utf8.constData(), utf8.size());
    return shared(previous ? core::reparse(*previous, markdown, options) : core::parse(markdown, options));
}

} // namespace

// A worker's parse of the text as it was at input serial `serial`.
struct MarkdownModel::ParseResult
{
    quint64 serial;
    std::shared_ptr<const core::Document> parsed;
};

MarkdownModel::MarkdownModel(QTextDocument *document)
    : QObject(document)
    , m_doc(document)
{
    m_job.watcher = new QFutureWatcher<std::shared_ptr<ParseResult>>(this);
    connect(m_job.watcher, &QFutureWatcher<std::shared_ptr<ParseResult>>::finished, this,
            &MarkdownModel::backgroundParseDone);
    m_timer.setSingleShot(true);
    m_timer.setInterval(reparseDelay());
    connect(&m_timer, &QTimer::timeout, this, &MarkdownModel::reparseDue);
    // contentsChange fires for text edits only (highlighter format changes go
    // to the layout alone), and before the views hear about the change.
    connect(document, &QTextDocument::contentsChange, this, &MarkdownModel::documentChanged);
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString &key) {
        if (affectsParse(key)) {
            m_dirty = true;
            m_spanEdit = {};
            ++m_revision;
            ++m_inputSerial;
        } else if (!affectsRendering(key)) {
            return;
        }
        ++m_optionsRevision;
        Q_EMIT optionsChanged();
    });
}

bool MarkdownModel::rareImagesAllowed() const
{
    const QString mode = Settings::instance().text(key::rareImages);
    return mode == u"always" || (mode == u"ask" && m_allowRare);
}

void MarkdownModel::allowRareImages()
{
    m_allowRare = true;
    Q_EMIT rareConsentChanged();
}

void MarkdownModel::setRemoteConsent(RemoteConsent consent)
{
    if (m_remoteConsent == consent)
        return;
    m_remoteConsent = consent;
    Q_EMIT remoteConsentChanged();
}

core::RenderOptions MarkdownModel::options()
{
    Settings &s = Settings::instance();
    const QString frontMatter = s.text(key::frontMatter);
    return core::RenderOptions{
        s.flag(key::breaks),
        s.flag(key::linkify),
        s.flag(key::typographer),
        s.flag(key::renderMath),
        static_cast<uint8_t>(frontMatter == QLatin1String("hide") ? 0 : frontMatter == QLatin1String("code") ? 1 : 2),
        0,
        0,
    };
}

quint8 MarkdownModel::diagramOption(folding::DiagramLanguage language)
{
    return language == folding::DiagramLanguage::Mermaid ? 1 : language == folding::DiagramLanguage::Graphviz ? 2 : 0;
}

core::RenderOptions MarkdownModel::parseOptions() const
{
    core::RenderOptions result = options();
    result.diagram = diagramOption(m_diagram);
    return result;
}

void MarkdownModel::setDiagram(folding::DiagramLanguage language)
{
    if (m_diagram == language)
        return;
    m_diagram = language;
    m_dirty = true;
    m_spanEdit = {};
    ++m_revision;
    ++m_inputSerial;
    ++m_optionsRevision;
    Q_EMIT optionsChanged();
    Q_EMIT diagramChanged();
}

const rust::Vec<core::Block> &MarkdownModel::blocks()
{
    flush();
    return m_parsed->blocks();
}

int MarkdownModel::blockAt(int line)
{
    flush();
    const int i = spanAt(line);
    return i >= 0 ? m_spans[i].block : -1;
}

const std::vector<MarkdownModel::Span> &MarkdownModel::spans()
{
    // Silent: the caller is a view rebuilding its rows from this.
    if (m_dirty && !m_awaiting)
        reparse();
    return m_spans;
}

int MarkdownModel::spanAt(int line)
{
    const auto &all = spans();
    auto it = std::upper_bound(all.begin(), all.end(), line, [](int l, const Span &s) { return l < s.first; });
    if (it == all.begin())
        return -1;
    --it;
    return line <= it->last ? int(it - all.begin()) : -1;
}

void MarkdownModel::flush()
{
    if (!m_dirty && !m_pending)
        return;
    reparse();
    Q_EMIT reparsed();
}

void MarkdownModel::flushInBackground()
{
    // (A parse the views wait for is on its way.)
    if ((!m_dirty && !m_pending) || m_awaiting)
        return;
    // Unusable spans can't wait: the views need them now. Small documents
    // parse in a few milliseconds.
    if (m_dirty || m_doc->characterCount() <= backgroundParseChars) {
        flush();
        return;
    }
    startJob();
}

bool MarkdownModel::parseInBackground()
{
    if (m_awaiting)
        return true;
    if (!m_dirty || m_doc->characterCount() <= backgroundShowChars)
        return false;
    m_awaiting = true;
    m_spans.clear();
    m_spanEdit = {};
    ++m_revision;
    startJob();
    return true;
}

void MarkdownModel::startJob()
{
    if (m_job.running) {
        m_job.again = true;
        return;
    }
    m_job.running = true;
    m_job.again = false;
    // The worker gets copies and shared, immutable values only: the text
    // (toRawText is a deep copy), the options, the last parse and the promise
    // it shares with the watcher. The model may be gone by the time it
    // finishes; then nobody watches the result.
    auto promise = std::make_shared<QPromise<std::shared_ptr<ParseResult>>>();
    promise->start();
    m_job.watcher->setFuture(promise->future());
    QThreadPool::globalInstance()->start([promise, serial = m_inputSerial, text = m_doc->toRawText(),
                                          options = parseOptions(), previous = previousParse()]() mutable {
        // (Moved: a copy would be detached by parseText, one more of it.)
        auto result = std::make_shared<ParseResult>(ParseResult{serial, parseText(std::move(text), options, previous)});
        previous.reset();
        releaseFreedMemory();
        promise->addResult(std::move(result));
        promise->finish();
    }, 10);
}

void MarkdownModel::backgroundParseDone()
{
    m_job.running = false;
    const std::shared_ptr<ParseResult> result =
        m_job.watcher->future().resultCount() > 0 ? m_job.watcher->result() : nullptr;
    // Only a parse of the text as it is now may replace the spans; one of
    // older text, or one that a synchronous flush() overtook, is dropped.
    if (result && result->serial == m_inputSerial && (m_pending || m_awaiting)) {
        apply(result->parsed);
        Q_EMIT reparsed();
        return;
    }
    if (m_awaiting) {
        // The views still wait: parse the text as it is now, starting from
        // this result (only the blocks around the edits are parsed again).
        if (result && result->serial != m_inputSerial)
            m_draft = result->parsed;
        startJob();
        return;
    }
    if (m_job.again)
        flushInBackground();
}

void MarkdownModel::documentChanged(int from, int, int added)
{
    ++m_inputSerial;
    if (m_dirty)
        return;
    // As in TextView: lines [first, oldLast] were replaced by [first, lastNew].
    const int newCount = m_doc->blockCount();
    const int delta = newCount - m_lineCount;
    const int first = qMax(0, m_doc->findBlock(from).blockNumber());
    const int endPos = qBound(0, from + added, m_doc->characterCount() - 1);
    const int lastNew = qMax(first, m_doc->findBlock(endPos).blockNumber());
    const int oldLast = lastNew - delta;
    ++m_revision;
    if (oldLast < first || oldLast >= m_lineCount || lastNew - first > maxShiftedLines
        || oldLast - first > maxShiftedLines) {
        m_dirty = true;
        m_spanEdit = {};
        m_timer.stop();
        return;
    }

    // Spans before the edit stay, spans after it move by delta, and the
    // edited lines plus every span they touched become one unparsed span.
    // The spans are in order and apart, so the touched ones are [lo, hi).
    const auto lo = std::lower_bound(m_spans.begin(), m_spans.end(), first,
                                     [](const Span &s, int line) { return s.last < line; });
    const auto hi = std::upper_bound(lo, m_spans.end(), oldLast, [](int line, const Span &s) { return line < s.first; });
    const int editedAt = int(lo - m_spans.begin());
    const int touched = int(hi - lo);
    Span edited{first, lastNew, -1, -1};
    int touchedUnparsed = 0;
    if (touched > 0) {
        const Span &tail = *(hi - 1);
        edited.first = qMin(first, lo->first);
        edited.last = tail.last > oldLast ? tail.last + delta : lastNew;
        edited.previous = touched == 1 ? (tail.block >= 0 ? tail.block : tail.previous) : -1;
        touchedUnparsed = int(std::count_if(lo, hi, [](const Span &s) { return s.block < 0; }));
    }
    // (In place: a large document has a span for every block, and a copy of
    // them all for every key typed took longer than the rest of the edit.)
    if (touched == 1) {
        *lo = edited;
    } else {
        const auto at = m_spans.erase(lo, hi);
        m_spans.insert(at, edited);
    }
    if (delta != 0) {
        for (auto it = m_spans.begin() + editedAt + 1; it != m_spans.end(); ++it) {
            it->first += delta;
            it->last += delta;
        }
    }
    m_spanEdit = {m_revision - 1, editedAt, touched, delta};
    m_unparsedSpans += 1 - touchedUnparsed;
    m_lineCount = newCount;
    m_pending = true;
    m_timer.start();
}

void MarkdownModel::reparse()
{
    // Small documents parse whole, as they always did.
    const bool large = m_doc->characterCount() > backgroundParseChars;
    apply(parseText(m_doc->toRawText(), parseOptions(), large ? previousParse() : nullptr));
}

void MarkdownModel::apply(std::shared_ptr<const core::Document> parsed)
{
    // Freeing a large document's blocks takes milliseconds (about 3 ms at
    // 10 MB): the thread pool does it, and gives the memory back.
    if (m_parsed && m_parsed->blocks().size() > 4096) {
        QThreadPool::globalInstance()->start([old = std::move(m_parsed)]() mutable {
            old.reset();
            releaseFreedMemory();
        }, -2);
    }
    m_parsed = std::move(parsed);
    m_draft.reset();
    m_awaiting = false;
    const rust::Vec<core::Block> &blocks = m_parsed->blocks();
    m_lineCount = m_doc->blockCount();
    m_spans.clear();
    m_spans.reserve(blocks.size());
    int next = 0;
    for (int i = 0; i < int(blocks.size()); ++i) {
        const core::Block &b = blocks[i];
        const int first = qMax(int(b.first_line), next);
        const int last = int(qMin<size_t>(b.last_line, size_t(m_lineCount - 1)));
        if (last < first)
            continue;
        m_spans.push_back({first, last, i, -1});
        next = last + 1;
    }
    m_dirty = false;
    m_pending = false;
    m_spanEdit = {};
    m_unparsedSpans = 0;
    m_timer.stop();
    ++m_revision;
    ++m_parseGeneration;
}

QString MarkdownModel::sourceText(int firstLine, int lastLine) const
{
    QString text;
    int line = firstLine;
    for (QTextBlock b = m_doc->findBlockByNumber(firstLine); b.isValid() && line <= lastLine; b = b.next(), ++line) {
        if (line > firstLine)
            text += u'\n';
        text += b.text();
    }
    return text;
}

} // namespace vn
