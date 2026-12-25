// The parsed block structure of a Markdown document, kept current with the
// QTextDocument. Shared by every visual view of the document.
#pragma once

#include "markdown/Folding.h"
#include "vn_core_bridge/lib.h"

#include <QObject>
#include <QString>
#include <QTimer>

#include <memory>
#include <span>
#include <vector>

class QTextDocument;
template<typename T> class QFutureWatcher;

namespace vn {

class MarkdownModel : public QObject
{
    Q_OBJECT

public:
    explicit MarkdownModel(QTextDocument *document);

    QTextDocument *document() const { return m_doc; }

    // Top-level blocks in document order, reparsed first if the document
    // changed since the last parse.
    const rust::Vec<core::Block> &blocks();
    // Index into blocks() of the block containing line, or -1 (also
    // reparses first).
    int blockAt(int line);
    // The source text of lines [first, last], joined with '\n'.
    QString sourceText(int firstLine, int lastLine) const;

    // Views don't wait for a reparse on every keystroke: they read spans,
    // the last parse's blocks with their lines moved by the edits since.
    // Lines an edit touched become one span with block -1; previous is the
    // block it replaced when exactly one did (its old rendering can stand in
    // until the reparse), else -1. A reparse follows reparseDelay() after the
    // last edit (see reparseDue) and emits reparsed.
    struct Span
    {
        int first = 0;
        int last = 0;
        int block = -1;
        int previous = -1;
    };
    const std::vector<Span> &spans();
    // Index into spans() of the span containing line, or -1. Doesn't reparse
    // unless nothing usable is parsed yet.
    int spanAt(int line);
    // A block of the last parse (valid until the next reparsed signal).
    const core::Block &parsedBlock(int index) const { return m_parsed->blocks()[index]; }
    // All the blocks of the last parse (valid until the next reparsed signal).
    std::span<const core::Block> parsedBlocks() const
    {
        return m_parsed ? std::span<const core::Block>(m_parsed->blocks().data(), m_parsed->blocks().size())
                        : std::span<const core::Block>();
    }
    // Blocks of the last parse, without reparsing (0 before the first).
    int parsedBlockCount() const { return m_parsed ? int(m_parsed->blocks().size()) : 0; }
    // Bumped whenever spans() changes (edits and reparses).
    int revision() const { return m_revision; }
    // Bumped by every parse.
    int parseGeneration() const { return m_parseGeneration; }
    // How the last edit changed the spans, when it did so in place (not a
    // reparse or a whole new set): the spans [first, first + replaced) of
    // the revision before are now the single unparsed span `first`, and the
    // lines after it moved by lineDelta. A view that built its rows at
    // revisionBefore, and sees the revision one past it, can patch them.
    struct SpanEdit
    {
        int revisionBefore = -1;
        int first = 0;
        int replaced = 0;
        int lineDelta = 0;
    };
    const SpanEdit &lastSpanEdit() const { return m_spanEdit; }
    // Spans edited since the last parse (block -1).
    int unparsedSpans() const { return m_unparsedSpans; }
    bool hasPendingEdits() const { return m_pending || m_dirty; }
    // Never wake a hidden Visual view for the outline. A worker's result
    // only reaches m_parsed if it still matches m_inputSerial.
    const rust::Vec<core::Heading> *currentHeadings() const
    {
        if (hasPendingEdits() || !m_parsed || !m_parsed->has_outline())
            return nullptr;
        return &m_parsed->parsed_headings();
    }
    // Reparses now if edits are pending; emits reparsed if it did. Always
    // synchronous: when it returns, blocks() and spans() match the document.
    void flush();
    // As flush(), except that a large document (see backgroundParseChars) is
    // parsed on a worker thread: reparsed is emitted later, once the result
    // is applied. A result for text that has been edited since is dropped
    // (the edits keep their spans), and the parse runs again if asked for
    // meanwhile.
    void flushInBackground();
    // A worker thread is parsing the document.
    bool isParsingInBackground() const { return m_job.running; }
    // Whether spans() can be read without parsing the whole document first
    // (false before the first parse, after big edits and parse settings).
    bool hasUsableSpans() const { return !m_dirty; }
    // For a view about to show a document whose spans are unusable: a large
    // one (see backgroundShowChars) is parsed on a worker thread instead, and
    // spans() is empty until reparsed is emitted (the view shows the source
    // meanwhile); returns whether it is (or already was). A smaller one is
    // left to spans(), which parses it at once. Edits made meanwhile are
    // parsed after, from the worker's result; flush() still parses at once.
    bool parseInBackground();
    // parseInBackground() is under way: spans() is empty, not out of date.
    bool isAwaitingParse() const { return m_awaiting; }
    // Whether the last parse only parsed the blocks around the edits again
    // (see core::reparse); for tests.
    bool lastParseSpliced() const { return m_parsed && m_parsed->spliced(); }
    static int reparseDelay() { return 120; }
    // Parsing costs about 18 ms per MB; past this many characters edit
    // pauses parse off the GUI thread.
    static constexpr qsizetype backgroundParseChars = 256 * 1024;
    // Past this many characters a view being shown doesn't wait for the
    // first parse (see parseInBackground); smaller ones show rendered at once.
    static constexpr qsizetype backgroundShowChars = 1024 * 1024;

    // Bumped whenever rendering options change, so views drop cached renders.
    int optionsRevision() const { return m_optionsRevision; }
    // The parse settings of Preferences (every model has the same, but for
    // a diagram file's: see parseOptions).
    static core::RenderOptions options();
    // The document is a diagram file: all of it is one diagram block, in this
    // language (None: it is Markdown).
    folding::DiagramLanguage diagram() const { return m_diagram; }
    void setDiagram(folding::DiagramLanguage language);
    static quint8 diagramOption(folding::DiagramLanguage language); // As RenderOptions::diagram
    // options(), for this document.
    core::RenderOptions parseOptions() const;

    // Whether the user agreed to download the document's remote pictures,
    // for this session. Nothing is fetched while Undecided; Deny is final
    // (the views stop asking).
    enum class RemoteConsent { Undecided, Allow, Deny };
    bool rareImagesAllowed() const;
    void allowRareImages();
    RemoteConsent remoteConsent() const { return m_remoteConsent; }
    void setRemoteConsent(RemoteConsent consent);

Q_SIGNALS:
    void optionsChanged();
    // The text is another kind of document now (see setDiagram).
    void diagramChanged();
    void remoteConsentChanged();
    void rareConsentChanged();
    void rareImageBlocked();
    // Edits have settled; a visible view calls flush() (hidden ones don't,
    // so Source mode never parses).
    void reparseDue();
    // spans() and blocks() were replaced by a reparse.
    void reparsed();

private:
    struct ParseResult;

    void reparse();
    void apply(std::shared_ptr<const core::Document> parsed);
    void documentChanged(int from, int removed, int added);
    void startJob();
    void backgroundParseDone();
    // What the next parse starts from: the newest parse, applied or not.
    std::shared_ptr<const core::Document> previousParse() const { return m_draft ? m_draft : m_parsed; }

    QTextDocument *m_doc;
    // The last parse; also what the next parse of a large document starts from.
    std::shared_ptr<const core::Document> m_parsed;
    // A worker's parse of text edited before it could be applied, kept for
    // the next parse to start from while the spans wait (see m_awaiting).
    std::shared_ptr<const core::Document> m_draft;
    std::vector<Span> m_spans;
    QTimer m_timer;
    int m_lineCount = 0;      // Lines when m_spans were last made consistent.
    bool m_dirty = true;      // Spans unusable: parse before reading them.
    bool m_pending = false;   // Spans shifted by edits, a reparse is due.
    bool m_awaiting = false;  // Unusable spans emptied for a worker's parse.
    int m_revision = 0;
    int m_parseGeneration = 0;
    SpanEdit m_spanEdit;
    int m_unparsedSpans = 0;
    int m_optionsRevision = 0;
    // Bumped by every edit and every change of a parse setting: a parse of
    // the text taken at one value is current while it stays the same.
    quint64 m_inputSerial = 0;
    struct
    {
        QFutureWatcher<std::shared_ptr<ParseResult>> *watcher = nullptr;
        bool running = false;
        bool again = false; // Asked for while a parse of older text ran.
    } m_job;
    folding::DiagramLanguage m_diagram = folding::DiagramLanguage::None;
    bool m_allowRare = false;
    RemoteConsent m_remoteConsent = RemoteConsent::Undecided;
};

} // namespace vn
