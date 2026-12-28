#include "BareAlgorithms.h"

#include "../editor/TextView.h"
#include "vn_core_bridge/lib.h"

#include <QFutureWatcher>
#include <QPromise>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QThreadPool>

#include <atomic>
#include <memory>

namespace vn {

namespace {

constexpr QStringView mention = u"\\begin{algorithm";

std::atomic_int parses = 0;

} // namespace

BareAlgorithms::BareAlgorithms(QTextDocument *document, QObject *parent)
    : QObject(parent)
    , m_doc(document)
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(delay);
    connect(&m_timer, &QTimer::timeout, this, &BareAlgorithms::due);
    // (Text edits only: highlighting does not emit contentsChange.)
    connect(document, &QTextDocument::contentsChange, this, [this](int from, int, int added) { edited(from, added); });
}

int BareAlgorithms::parseCount()
{
    return parses;
}

void BareAlgorithms::edited(int from, int added)
{
    if (m_dismissed)
        return;
    ++m_serial;
    if (!m_mayMention) {
        // There was none: a new one is where the edit is, or was made by what
        // it joined. (Long pastes are looked through after the pause.)
        constexpr int mostLooked = 4096;
        if (added <= mostLooked) {
            const int around = int(mention.size());
            const int start = qMax(0, from - around);
            const int end = qMin(from + added + around, m_doc->characterCount() - 1);
            QString text;
            for (int i = start; i < end; ++i)
                text += m_doc->characterAt(i);
            if (!text.contains(mention))
                return;
        }
        m_mayMention = true;
    }
    m_stale = true;
    m_timer.start();
}

// Only values, no Qt objects: also runs on a worker thread.
BareAlgorithms::Look BareAlgorithms::look(QString text)
{
    Look result;
    result.mentioned = text.contains(mention);
    if (!result.mentioned)
        return result;
    ++parses;
    text.replace(QChar::ParagraphSeparator, u'\n');
    const QByteArray utf8 = text.toUtf8();
    for (const core::BareAlgorithm &a : core::bare_algorithms(rust::Str(utf8.constData(), utf8.size())))
        result.found.append({int(a.first_line), int(a.last_line), int(a.fence)});
    return result;
}

void BareAlgorithms::refresh()
{
    if (m_dismissed || !m_stale || m_running)
        return; // (A worker's answer to older text brings the next look.)
    const int chars = m_doc->characterCount();
    if (chars > mostChars) {
        apply({true, {}});
        return;
    }
    if (chars <= backgroundChars) {
        apply(look(m_doc->toRawText()));
        return;
    }
    m_running = true;
    // The worker gets a copy of the text; this may be gone when it is done,
    // and then nobody watches the result.
    auto promise = std::make_shared<QPromise<Look>>();
    promise->start();
    auto *watcher = new QFutureWatcher<Look>(this);
    connect(watcher, &QFutureWatcher<Look>::finished, this, [this, watcher, serial = m_serial] {
        watcher->deleteLater();
        m_running = false;
        if (serial == m_serial)
            apply(watcher->result());
        else if (!m_timer.isActive())
            Q_EMIT due(); // (Else it comes after the pause.)
    });
    watcher->setFuture(promise->future());
    QThreadPool::globalInstance()->start([promise, text = m_doc->toRawText()]() mutable {
        promise->addResult(look(std::move(text)));
        promise->finish();
    });
}

void BareAlgorithms::apply(const Look &look)
{
    m_timer.stop();
    m_stale = false;
    m_mayMention = look.mentioned;
    if (m_dismissed || m_found == look.found)
        return;
    m_found = look.found;
    Q_EMIT changed();
}

void BareAlgorithms::dismiss()
{
    if (m_dismissed)
        return;
    m_dismissed = true;
    m_timer.stop();
    m_found.clear();
    Q_EMIT changed();
}

void BareAlgorithms::putInCodeBlocks()
{
    if (m_dismissed)
        return;
    // Clicked before the pause after an edit: the lines are not those now.
    if (m_stale)
        apply(look(m_doc->toRawText()));
    const QList<Found> found = m_found;
    if (found.isEmpty())
        return;
    const auto isBlank = [](const QTextBlock &block) { return !block.isValid() || block.text().trimmed().isEmpty(); };
    QTextCursor cursor(m_doc);
    cursor.beginEditBlock();
    // From the last to the first, so that the lines of the others stay.
    for (qsizetype i = found.size() - 1; i >= 0; --i) {
        const Found &f = found.at(i);
        const QTextBlock first = m_doc->findBlockByNumber(f.first);
        const QTextBlock last = m_doc->findBlockByNumber(f.last);
        const QTextBlock after = last.next();
        const QString fence(f.fence, u'`');
        // What comes next in the text gets a blank line before it. (Another
        // of these has one of its own by now.)
        if (after.isValid()) {
            // At the start of the next line, not the end of this one: a caret
            // there stays inside.
            cursor.setPosition(after.position());
            TextView::insertText(cursor, fence + (isBlank(after) ? QStringLiteral("\n") : QStringLiteral("\n\n")));
        } else {
            cursor.setPosition(last.position() + last.length() - 1);
            TextView::insertText(cursor, u'\n' + fence);
        }
        cursor.setPosition(first.position());
        TextView::insertText(cursor, (isBlank(first.previous()) ? QString() : QStringLiteral("\n")) + fence
                                         + QStringLiteral("pseudocode\n"));
    }
    cursor.endEditBlock();
    // (The edits made it look again.)
    refresh();
}

} // namespace vn
