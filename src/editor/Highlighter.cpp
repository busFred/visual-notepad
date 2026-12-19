#include "Highlighter.h"

#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Format>
#include <KSyntaxHighlighting/State>
#include <KSyntaxHighlighting/Theme>

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTimer>

#include <algorithm>
#include <climits>

namespace vn {

namespace {

// Highlighter::sliceBudgetNs, or what a test set.
qint64 &sliceBudget()
{
    static qint64 ns = Highlighter::sliceBudgetNs;
    return ns;
}
// Lines a view shows are coloured from this far above, so that a code block
// or comment opened just before them is usually seen.
constexpr int leadInLines = 50;
int &firstPaintWait()
{
    static int ms = Highlighter::firstPaintWaitMs;
    return ms;
}

bool &sliced()
{
    static bool on = false;
    return on;
}

// A block's line state: what the next line starts from.
struct BlockState : QTextBlockUserData
{
    explicit BlockState(KSyntaxHighlighting::State s)
        : state(std::move(s))
    {
    }
    KSyntaxHighlighting::State state;
    // Coloured ahead of the in-order pass, maybe from a wrong start.
    bool ahead = false;
};

BlockState *stateOf(const QTextBlock &block)
{
    return static_cast<BlockState *>(block.userData());
}

// The definitions that have coloured a line in this process. The first line
// of one loads it and every definition it includes (72 ms for Markdown, which
// includes 44), so the first colouring of a cold definition waits for the
// window's first paint.
QSet<QString> &warmDefinitions()
{
    static QSet<QString> names;
    return names;
}

} // namespace

// Runs the slices of every highlighter that has some to do, within one
// budget per turn of the event loop.
class SliceScheduler : public QObject
{
public:
    // Never destroyed: files, and so highlighters, may outlive the
    // application object.
    static SliceScheduler &instance()
    {
        static auto *scheduler = new SliceScheduler;
        return *scheduler;
    }

    void add(Highlighter *highlighter)
    {
        if (!m_queue.contains(highlighter))
            m_queue.append(highlighter);
        m_timer.start();
    }

    // Like add(), but not before a widget has painted (or the wait is over):
    // the user sees the text, uncoloured, a frame earlier.
    void addAfterPaint(Highlighter *highlighter)
    {
        if (m_cold.contains(highlighter))
            return;
        m_cold.append(highlighter);
        if (!m_waiting) {
            m_waiting = true;
            qApp->installEventFilter(this);
            m_fallback.start(firstPaintWait());
        }
    }

    void remove(Highlighter *highlighter)
    {
        m_queue.removeAll(highlighter);
        m_cold.removeAll(highlighter);
    }

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (m_waiting && event->type() == QEvent::Paint) {
            // After this paint is done: the next turn of the event loop.
            m_waiting = false;
            m_fallback.stop();
            QTimer::singleShot(0, this, &SliceScheduler::releaseCold);
        }
        return false;
    }

private:
    SliceScheduler()
    {
        m_timer.setSingleShot(true);
        m_timer.setInterval(0);
        connect(&m_timer, &QTimer::timeout, this, &SliceScheduler::run);
        m_fallback.setSingleShot(true);
        connect(&m_fallback, &QTimer::timeout, this, [this] {
            m_waiting = false;
            releaseCold();
        });
    }

    void releaseCold()
    {
        if (qApp)
            qApp->removeEventFilter(this);
        const QList<Highlighter *> cold = std::exchange(m_cold, {});
        for (Highlighter *highlighter : cold)
            add(highlighter);
    }

    void run()
    {
        QElapsedTimer clock;
        clock.start();
        // Files on screen first, then the others in turn: one that ran goes
        // to the back (runSlice() adds it again).
        std::stable_partition(m_queue.begin(), m_queue.end(), [](const Highlighter *h) { return h->isShown(); });
        for (bool any = false; !m_queue.isEmpty(); any = true) {
            const qint64 left = sliceBudget() - clock.nsecsElapsed();
            if (left <= 0 && any)
                break;
            m_queue.takeFirst()->runSlice(std::max<qint64>(left, 0));
        }
        if (!m_queue.isEmpty())
            m_timer.start();
    }

    QTimer m_timer;
    QTimer m_fallback;
    QList<Highlighter *> m_queue;
    QList<Highlighter *> m_cold; // Waiting for the first paint.
    bool m_waiting = false;
};

Highlighter::Highlighter(QObject *parent)
    : QObject(parent)
{
}

Highlighter::~Highlighter()
{
    // Without the colours: the document may be going too.
    stopSlices();
    if (m_doc)
        disconnect(m_doc, nullptr, this, nullptr);
}

void Highlighter::setSliced(bool on)
{
    sliced() = on;
}

bool Highlighter::isSliced()
{
    return sliced();
}

void Highlighter::setSliceBudgetNs(qint64 ns)
{
    sliceBudget() = ns;
}

void Highlighter::setFirstPaintWaitMs(int ms)
{
    firstPaintWait() = ms;
}

bool Highlighter::slicesFor(int chars) const
{
    return sliced() && chars > slicedFromChars;
}

void Highlighter::setVisibleLines(std::function<QList<std::pair<int, int>>()> lines)
{
    m_visibleLines = std::move(lines);
}

void Highlighter::attach(QTextDocument *doc, bool afterPaint)
{
    if (m_doc == doc)
        return;
    detach();
    if (!doc)
        return;
    m_doc = doc;
    connect(doc, &QTextDocument::contentsChange, this, &Highlighter::onContentsChange);
    connect(doc, &QTextDocument::contentsChanged, this, &Highlighter::onContentsChanged);
    recolourAll(afterPaint);
}

void Highlighter::detach()
{
    stopSlices();
    m_sliceAfterEdit = false;
    if (!m_doc)
        return;
    disconnect(m_doc, nullptr, this, nullptr);
    clearAll();
    settle();
    QTextDocument *doc = m_doc;
    m_doc = nullptr;
    Q_EMIT highlighted(0, doc->blockCount() - 1);
}

void Highlighter::setDefinition(const KSyntaxHighlighting::Definition &def)
{
    const bool changed = definition() != def;
    AbstractHighlighter::setDefinition(def);
    if (!changed)
        return;
    m_warm = false;
    m_formats.clear();
    if (m_doc)
        recolourAll();
}

void Highlighter::setTheme(const KSyntaxHighlighting::Theme &theme)
{
    AbstractHighlighter::setTheme(theme);
    m_formats.clear();
    if (m_doc)
        recolourAll();
}

void Highlighter::clearAll()
{
    for (QTextBlock block = m_doc->begin(); block.isValid(); block = block.next()) {
        // Formats and user data come together (colour()): none without.
        if (!block.userData())
            continue;
        if (!block.layout()->formats().isEmpty())
            block.layout()->clearFormats();
        block.setUserData(nullptr);
    }
}

void Highlighter::settle()
{
    // QTextLayout::setFormats() records a change of the block in the
    // document, which the next edit would report as its own: every block
    // coloured since, as if edited (a 5 MB recolouring on the first
    // keystroke). Reported now instead, to nobody: the views hear of the
    // colours through highlighted(). Never inside an edit's notification,
    // where it would widen what the edit reports.
    const QSignalBlocker layoutBlocker(m_doc->documentLayout());
    m_doc->markContentsDirty(0, 0);
}

void Highlighter::recolourAll(bool afterPaint)
{
    stopSlices();
    clearAll();
    if (!definition().isValid()) {
        // Plain text: nothing to colour, no state to keep (see colour()).
        settle();
        Q_EMIT highlighted(0, m_doc->blockCount() - 1);
        return;
    }
    const bool cold = isCold();
    if (cold || (afterPaint && sliced()) || slicesFor(m_doc->characterCount())) {
        m_frontier = QTextCursor(m_doc);
        settle();
        Q_EMIT highlighted(0, m_doc->blockCount() - 1);
        if (cold || (afterPaint && sliced()))
            SliceScheduler::instance().addAfterPaint(this);
        else
            runSlice(sliceBudget());
        return;
    }
    for (QTextBlock block = m_doc->begin(); block.isValid(); block = block.next())
        colour(block, true);
    settle();
    Q_EMIT highlighted(0, m_doc->blockCount() - 1);
}

bool Highlighter::isCold()
{
    if (!sliced() || m_warm || !definition().isValid())
        return false;
    // Loaded by an earlier file, or by another highlighter.
    m_warm = warmDefinitions().contains(definition().name());
    return !m_warm;
}

const QTextCharFormat &Highlighter::textFormat(const KSyntaxHighlighting::Format &format)
{
    // What KSyntaxHighlighting::SyntaxHighlighter makes of a format.
    const int id = format.isValid() ? format.id() : 0;
    auto it = m_formats.find(id);
    if (it != m_formats.end())
        return *it;
    const KSyntaxHighlighting::Theme t = theme();
    QTextCharFormat tf;
    // Always a foreground, so the palette never shows through.
    tf.setForeground(format.textColor(t));
    if (format.hasBackgroundColor(t))
        tf.setBackground(format.backgroundColor(t));
    if (format.isBold(t))
        tf.setFontWeight(QFont::Bold);
    if (format.isItalic(t))
        tf.setFontItalic(true);
    if (format.isUnderline(t))
        tf.setFontUnderline(true);
    if (format.isStrikeThrough(t))
        tf.setFontStrikeOut(true);
    return *m_formats.insert(id, tf);
}

void Highlighter::applyFormat(int offset, int length, const KSyntaxHighlighting::Format &format)
{
    if (length == 0)
        return;
    const QTextCharFormat &tf = textFormat(format);
    // One range for neighbours alike, as QSyntaxHighlighter makes them.
    if (!m_ranges.isEmpty()) {
        QTextLayout::FormatRange &last = m_ranges.last();
        if (last.start + last.length == offset && last.format == tf) {
            last.length += length;
            return;
        }
    }
    m_ranges.append({offset, length, tf});
}

bool Highlighter::colour(const QTextBlock &block, bool inOrder)
{
    if (!m_warm && definition().isValid()) {
        m_warm = true;
        warmDefinitions().insert(definition().name());
    }
    const BlockState *before = stateOf(block.previous());
    m_ranges.clear();
    // Only the start of a long line is coloured: not all of it copied. (A
    // short line is copied whole, which is quicker than a character at a time.)
    QString text;
    if (block.length() - 1 <= maxLineChars) {
        text = block.text();
    } else {
        text.resize(maxLineChars);
        for (int i = 0; i < maxLineChars; ++i)
            text[i] = m_doc->characterAt(block.position() + i);
    }
    KSyntaxHighlighting::State state = highlightLine(text,
                                                     before ? before->state : KSyntaxHighlighting::State());
    QTextLayout *layout = block.layout();
    if (layout->formats() != m_ranges)
        layout->setFormats(m_ranges);
    ++m_colouredLines;
    BlockState *data = stateOf(block);
    if (!data) {
        data = new BlockState(std::move(state));
        data->ahead = !inOrder;
        QTextBlock(block).setUserData(data);
        return true;
    }
    // Coloured out of order, from a state that may be wrong: the in-order
    // pass may not take its end for where the text after it follows from.
    data->ahead = !inOrder;
    if (data->state == state)
        return false;
    data->state = std::move(state);
    return true;
}

namespace {

QTextDocument *notedDocument = nullptr;
std::vector<Highlighter::Change> notedChanges;

// The changes `changes` made one after the other, as the one change
// QTextDocument::contentsChange() tells of (see QTextDocumentPrivate::
// adjustDocumentChangesAndCursors()).
Highlighter::Change merged(const std::vector<Highlighter::Change> &changes)
{
    Highlighter::Change all;
    bool first = true;
    const auto add = [&](int at, int removed, int added) {
        if (first) {
            all = {at, removed, added};
            first = false;
            return;
        }
        int diff = 0;
        if (at + removed < all.at)
            diff = all.at - at - removed;
        else if (at > all.at + all.added)
            diff = at - (all.at + all.added);
        const int overlapStart = qMax(at, all.at);
        const int overlapEnd = qMin(at + removed, all.at + all.added);
        const int removedInside = qMax(0, overlapEnd - overlapStart);
        removed -= removedInside;
        all.at = qMin(all.at, at);
        all.removed += removed + diff;
        all.added += added - removedInside + diff;
    };
    // As TextView's Journal does: the removal, then the insertion.
    for (const Highlighter::Change &change : changes) {
        if (change.removed > 0)
            add(change.at, change.removed, 0);
        if (change.added > 0)
            add(change.at, 0, change.added);
    }
    return all;
}

// Where a position goes when `removed` characters at `at` go and then `added`
// come there.
int movedBy(int p, const Highlighter::Change &change, bool keepAtInsert)
{
    if (p < change.at || (keepAtInsert && p == change.at))
        return p;
    if (p > change.at)
        p = p >= change.at + change.removed ? p - change.removed : change.at;
    return p + change.added;
}

} // namespace

void Highlighter::noteChanges(QTextDocument *doc, std::vector<Change> changes)
{
    notedDocument = doc;
    notedChanges = std::move(changes);
}

void Highlighter::clearChanges(QTextDocument *doc)
{
    if (notedDocument == doc) {
        notedDocument = nullptr;
        notedChanges.clear();
    }
}

void Highlighter::onContentsChange(int from, int charsRemoved, int charsAdded)
{
    if (notedDocument == m_doc && notedChanges.size() > 1) {
        const Change all = merged(notedChanges);
        if (all.at == from && all.removed == charsRemoved && all.added == charsAdded) {
            // Where each change's text is now: the stretches the changes made,
            // later changes moving the earlier ones' (the carets are in order,
            // so mostly none does).
            std::vector<std::pair<int, int>> stretches;
            for (const Change &change : notedChanges) {
                for (auto it = stretches.rbegin(); it != stretches.rend() && it->second >= change.at; ++it) {
                    it->first = movedBy(it->first, change, true);
                    it->second = movedBy(it->second, change, false);
                }
                stretches.emplace_back(change.at, change.at + change.added);
                // A stretch is where lines joined or split too, even with no
                // text added.
            }
            std::sort(stretches.begin(), stretches.end());
            // Edits in order: each as the document reports one change. A
            // stretch inside the lines the one before coloured goes on from
            // there: its lines are done.
            int doneTo = -1;
            for (const auto &[start, end] : stretches) {
                if (start < doneTo) {
                    if (end <= doneTo)
                        continue;
                }
                colourEdit(start, 1, end - start);
                const QTextBlock last = m_doc->findBlock(end + 1);
                doneTo = last.isValid() ? last.position() + last.length() : m_doc->characterCount();
            }
            return;
        }
    }
    colourEdit(from, charsRemoved, charsAdded);
}

void Highlighter::colourEdit(int from, int charsRemoved, int charsAdded)
{
    // Plain text has no colours, and recolourAll() cleared what was there
    // when its definition went: nothing to keep up to date.
    if (!definition().isValid())
        return;
    // The start of the line the pass goes on from. (Its cursor can be inside
    // the line after an edit: text typed where it is, or a removal around it.
    // That line is not coloured in order yet, all of it.)
    const int frontier = m_frontier.isNull() ? INT_MAX : m_doc->findBlock(m_frontier.position()).position();
    QTextBlock block = m_doc->findBlock(from);
    const QTextBlock lastBlock = m_doc->findBlock(from + charsAdded + (charsRemoved > 0 ? 1 : 0));
    const int end = lastBlock.isValid() ? lastBlock.position() + lastBlock.length() : m_doc->characterCount();

    if (slicesFor(charsAdded) || isCold()) {
        // A big edit (a reload, a paste, undoing one) is coloured like a big
        // text: by the slices, the first one as soon as the edit is
        // complete (after the first paint, if it has to load the
        // definition). Its blocks count as not coloured yet.
        moveFrontierBack(block.position());
        for (; block.isValid() && block.position() < end; block = block.next()) {
            if (!block.userData())
                continue;
            if (!block.layout()->formats().isEmpty())
                block.layout()->clearFormats();
            block.setUserData(nullptr);
        }
        m_sliceAfterEdit = true;
        return;
    }

    // As QSyntaxHighlighter: the blocks the edit touched, then on while a
    // line ends in another state than it did. Inside the change
    // notification, the layout hears of the blocks recoloured past the edit
    // along with it (QTextLayout::setFormats() records them).
    QElapsedTimer clock;
    clock.start();
    bool changed = false;
    while (block.isValid() && (block.position() < end || changed)) {
        if (block.position() >= end) {
            // Not coloured, or the in-order pass will be there anyway (and
            // not skip it).
            if (!block.userData() || block.position() >= frontier) {
                resumeAt(block.position());
                break;
            }
            if (sliced() && clock.nsecsElapsed() > sliceBudget()) {
                moveFrontierBack(block.position());
                SliceScheduler::instance().add(this);
                break;
            }
        }
        changed = colour(block, block.position() < frontier);
        block = block.next();
    }
}

void Highlighter::onContentsChanged()
{
    if (m_sliceAfterEdit) {
        m_sliceAfterEdit = false;
        if (isCold())
            SliceScheduler::instance().addAfterPaint(this);
        else
            runSlice(sliceBudget());
    }
}

void Highlighter::moveFrontierBack(int position)
{
    if (m_frontier.isNull()) {
        m_doneToEnd = true;
        m_frontier = QTextCursor(m_doc);
        m_frontier.setPosition(position);
        return;
    }
    if (position >= m_frontier.position()) {
        // Ahead of the pass (its lines without colours): not to be skipped.
        resumeAt(position);
        return;
    }
    // Every place to go on from is at or after the pass.
    if (m_resume.isEmpty() || m_resume.first().position() != m_frontier.position())
        m_resume.prepend(m_frontier);
    m_frontier.setPosition(position);
}

int Highlighter::inOrderTo() const
{
    if (m_doneToEnd)
        return INT_MAX;
    if (!m_resume.isEmpty())
        return m_resume.last().position();
    return m_frontier.isNull() ? INT_MAX : m_frontier.position();
}

void Highlighter::resumeAt(int position)
{
    // Where the pass is, or past where it may skip to: it gets there anyway.
    if (m_frontier.isNull() || position <= m_doc->findBlock(m_frontier.position()).position()
        || position >= inOrderTo())
        return;
    const auto at = std::lower_bound(m_resume.begin(), m_resume.end(), position,
                                     [](const QTextCursor &c, int p) { return c.position() < p; });
    if (at != m_resume.end() && at->position() == position)
        return;
    QTextCursor cursor(m_doc);
    cursor.setPosition(position);
    m_resume.insert(at, cursor);
}

bool Highlighter::isShown() const
{
    return m_visibleLines && !m_visibleLines().isEmpty();
}

void Highlighter::runSlice(qint64 budgetNs)
{
    if (!m_doc || m_frontier.isNull())
        return;
    QElapsedTimer clock;
    clock.start();
    int first = INT_MAX;
    int last = -1;
    const auto colourLine = [&](const QTextBlock &block, int number, bool inOrder) {
        const bool changed = colour(block, inOrder);
        first = std::min(first, number);
        last = std::max(last, number);
        return changed;
    };

    QTextBlock next = m_doc->findBlock(m_frontier.position());
    int number = next.blockNumber();
    // What the views show first, where the pass has not been. Only blocks
    // without a state: one that has was coloured since.
    if (m_visibleLines) {
        for (const auto &[top, bottom] : m_visibleLines()) {
            int line = std::max(top - leadInLines, number);
            for (QTextBlock block = m_doc->findBlockByNumber(line); block.isValid() && line <= bottom;
                 block = block.next(), ++line) {
                if (!block.userData())
                    colourLine(block, line, false);
            }
        }
    }
    // Then on in order.
    for (bool any = false; next.isValid() && (!any || clock.nsecsElapsed() < budgetNs); any = true) {
        const BlockState *data = stateOf(next);
        const bool wasInOrder = data && !data->ahead;
        const bool changed = colourLine(next, number, true);
        // Places to go on from in this line: it is coloured.
        while (!m_resume.isEmpty() && m_resume.first().position() < next.position() + next.length())
            m_resume.removeFirst();
        if (wasInOrder && !changed && (!m_resume.isEmpty() || m_doneToEnd)) {
            // Back where the text was coloured in order, and this line ends
            // as it did: so does everything after it, up to the next place
            // to go on from (or the end).
            if (m_resume.isEmpty()) {
                next = QTextBlock();
                break;
            }
            next = m_doc->findBlock(m_resume.takeFirst().position());
            number = next.blockNumber();
            continue;
        }
        next = next.next();
        ++number;
    }
    if (next.isValid())
        m_frontier.setPosition(next.position());
    else
        stopSlices();
    settle();
    if (last >= 0)
        Q_EMIT highlighted(first, last);
    if (!m_frontier.isNull())
        SliceScheduler::instance().add(this);
}

void Highlighter::stopSlices()
{
    SliceScheduler::instance().remove(this);
    m_frontier = QTextCursor();
    m_resume.clear();
    m_doneToEnd = false;
}

} // namespace vn
