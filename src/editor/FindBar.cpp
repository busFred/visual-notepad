#include "FindBar.h"

#include "TextView.h"
#include "../Theme.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QPromise>
#include <QStyle>
#include <QTextDocument>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>

namespace vn {

namespace {

// Shared by every find bar, newest first, like VS Code's find history.
QStringList &history(bool replace)
{
    static QStringList find;
    static QStringList replacement;
    return replace ? replacement : find;
}

constexpr int historyLimit = 50;

// Documents up to this many characters are searched on the GUI thread (a few
// milliseconds); bigger ones on a worker.
constexpr int asyncThreshold = 256 * 1024;

// A search that has not finished after this long shows "..." in the counter.
constexpr int busyDelayMs = 120;

QThreadPool &searchPool()
{
    // Never destroyed: a catastrophic regex cannot be interrupted, and quitting
    // must not wait for it. Two threads, so one such search does not starve
    // every later one.
    static QThreadPool *pool = [] {
        auto *created = new QThreadPool;
        created->setMaxThreadCount(2);
        return created;
    }();
    return *pool;
}

} // namespace

// A search of a snapshot of the document, run on a worker.
struct FindBar::Job
{
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    quint64 revision = 0;
    search::Options options;
    QString text;
    int scopeStart = -1;
    int scopeEnd = -1;
    int limit = search::maxMatches;
    // Set for a Replace All that had to search again without the limit: the
    // matches are replaced, not shown.
    bool replaceAll = false;
    QString replacement;
    bool preserveCase = false;
    QList<search::Range> matches;
};

FindBar::FindBar(TextView *view, QWidget *parent)
    : QFrame(parent)
    , m_view(view)
    , m_find(new QLineEdit(this))
    , m_replace(new QLineEdit(this))
{
    setObjectName(QStringLiteral("FindBar"));
    setAttribute(Qt::WA_StyledBackground);

    m_toggleReplace = new QToolButton(this);
    m_toggleReplace->setObjectName(QStringLiteral("FindToggle"));
    m_toggleReplace->setCheckable(true);
    m_toggleReplace->setToolTip(tr("Toggle Replace"));
    m_toggleReplace->setFixedWidth(16);
    m_toggleReplace->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    connect(m_toggleReplace, &QToolButton::toggled, this, &FindBar::setReplaceVisible);

    m_caseOption = makeOption(QStringLiteral("Aa"), tr("Match Case (Alt+C)"));
    m_wordOption = makeOption(QStringLiteral("ab"), tr("Match Whole Word (Alt+W)"));
    m_regexOption = makeOption(QStringLiteral(".*"), tr("Use Regular Expression (Alt+R)"));
    m_preserveCaseOption = makeOption(QStringLiteral("AB"), tr("Preserve Case (Alt+P)"));
    QFont underlined = m_wordOption->font();
    underlined.setUnderline(true);
    m_wordOption->setFont(underlined);
    for (QToolButton *option : {m_caseOption, m_wordOption, m_regexOption})
        connect(option, &QToolButton::toggled, this, &FindBar::research);

    m_find->setPlaceholderText(tr("Find"));
    m_replace->setPlaceholderText(tr("Replace"));
    m_findField = makeField(m_find, {m_caseOption, m_wordOption, m_regexOption});
    QWidget *replaceField = makeField(m_replace, {m_preserveCaseOption});

    m_count = new QLabel(this);
    m_count->setObjectName(QStringLiteral("FindCount"));
    m_count->setMinimumWidth(68);

    QToolButton *previous = makeIconButton(QStringLiteral("arrow-up"), tr("Previous Match (Shift+Enter)"));
    QToolButton *next = makeIconButton(QStringLiteral("arrow-down"), tr("Next Match (Enter)"));
    m_inSelection = makeIconButton(QStringLiteral("selection"), tr("Find in Selection"));
    m_inSelection->setCheckable(true);
    QToolButton *closeButton = makeIconButton(QStringLiteral("close-hover"), tr("Close (Escape)"));
    connect(previous, &QToolButton::clicked, this, &FindBar::findPrevious);
    connect(next, &QToolButton::clicked, this, &FindBar::findNext);
    connect(closeButton, &QToolButton::clicked, this, &FindBar::close);
    connect(m_inSelection, &QToolButton::toggled, this, [this](bool on) {
        m_scope = QTextCursor();
        if (on) {
            m_scope = m_view->textCursor();
            if (!m_scope.hasSelection()) {
                // Nothing selected: search the caret's line.
                m_scope.movePosition(QTextCursor::StartOfBlock);
                m_scope.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            }
        }
        research();
    });

    auto *replaceOneButton = new QPushButton(tr("Replace"), this);
    auto *replaceAllButton = new QPushButton(tr("Replace All"), this);
    for (QPushButton *button : {replaceOneButton, replaceAllButton}) {
        button->setObjectName(QStringLiteral("FindButton"));
        button->setFocusPolicy(Qt::TabFocus);
    }
    replaceOneButton->setToolTip(tr("Replace (Enter)"));
    replaceAllButton->setToolTip(tr("Replace All (Ctrl+Alt+Enter)"));
    connect(replaceOneButton, &QPushButton::clicked, this, &FindBar::replaceOne);
    connect(replaceAllButton, &QPushButton::clicked, this, &FindBar::replaceAll);

    auto *findRow = new QHBoxLayout;
    findRow->setSpacing(4);
    findRow->addWidget(m_findField);
    findRow->addWidget(m_count);
    findRow->addWidget(previous);
    findRow->addWidget(next);
    findRow->addWidget(m_inSelection);
    findRow->addWidget(closeButton);

    m_replaceRow = new QWidget(this);
    auto *replaceRow = new QHBoxLayout(m_replaceRow);
    replaceRow->setContentsMargins(0, 0, 0, 0);
    replaceRow->setSpacing(4);
    replaceRow->addWidget(replaceField);
    replaceRow->addWidget(replaceOneButton);
    replaceRow->addWidget(replaceAllButton);
    replaceRow->addStretch(1);

    auto *rows = new QVBoxLayout;
    rows->setSpacing(4);
    rows->addLayout(findRow);
    rows->addWidget(m_replaceRow);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(4, 5, 6, 5);
    layout->setSpacing(4);
    layout->addWidget(m_toggleReplace);
    layout->addLayout(rows);

    for (QLineEdit *edit : {m_find, m_replace})
        edit->installEventFilter(this);
    connect(m_find, &QLineEdit::textEdited, this, [this] {
        m_historyIndex = -1;
        // Search once typing pauses rather than on every keystroke.
        m_selectAfterResearch = true;
        m_researchTimer.start();
    });

    m_researchTimer.setSingleShot(true);
    m_researchTimer.setInterval(100);
    connect(&m_researchTimer, &QTimer::timeout, this, &FindBar::research);
    m_busyTimer.setSingleShot(true);
    m_busyTimer.setInterval(busyDelayMs);
    connect(&m_busyTimer, &QTimer::timeout, this, [this] {
        if (m_job)
            m_count->setText(QStringLiteral("\u2026"));
    });
    connect(&m_jobWatcher, &QFutureWatcher<void>::finished, this, &FindBar::finishSearch);
    connect(m_view->document(), &QTextDocument::contentsChange, this, [this](int pos, int removed, int added) {
        // Keep the matches in step with the text, line by line, while typing.
        // A few edits per search; more (Replace All) are cheaper to scan again.
        if (!m_incremental)
            return;
        QTextDocument *document = m_view->document();
        if (!m_scope.isNull() || ++m_patchedEdits > 16
            || !search::patchMatches(document, search::Compiled(m_matchOptions), m_matches, pos, removed, added))
            m_incremental = false;
    });
    connect(m_view->document(), &QTextDocument::contentsChanged, this, [this] {
        ++m_revision;
        m_snapshot.clear();
        m_snapshotValid = false;
        // A search of the old text is of no use any more. Search again once
        // the edits pause, if anyone is looking at or waiting for the result.
        const bool wanted = isVisible() || m_job || !m_waiting.isEmpty();
        cancelSearch();
        if (wanted)
            m_researchTimer.start();
    });

    setReplaceVisible(false);
    hide();
}

FindBar::~FindBar()
{
    cancelSearch();
}

void FindBar::setView(TextView *view)
{
    if (m_view == view)
        return;
    m_view->setSearchHighlights({}, -1);
    m_view = view;
    m_snapshot.clear();
    m_snapshotValid = false;
    m_incremental = false;
    if (isVisible())
        research();
}

QWidget *FindBar::makeField(QLineEdit *edit, const QList<QToolButton *> &options)
{
    auto *field = new QWidget(this);
    field->setObjectName(QStringLiteral("FindInput"));
    field->setAttribute(Qt::WA_StyledBackground);
    field->setFixedWidth(230);
    auto *layout = new QHBoxLayout(field);
    layout->setContentsMargins(4, 1, 3, 1);
    layout->setSpacing(1);
    edit->setFrame(false);
    layout->addWidget(edit, 1);
    for (QToolButton *option : options)
        layout->addWidget(option);
    return field;
}

QToolButton *FindBar::makeOption(const QString &text, const QString &tip)
{
    auto *button = new QToolButton(this);
    button->setObjectName(QStringLiteral("FindOption"));
    button->setText(text);
    QFont font = theme::editorFont();
    font.setPixelSize(11);
    button->setFont(font);
    button->setFixedSize(QFontMetrics(font).horizontalAdvance(text) + 8, 18);
    button->setToolTip(tip);
    button->setCheckable(true);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

QToolButton *FindBar::makeIconButton(const QString &icon, const QString &tip)
{
    auto *button = new QToolButton(this);
    button->setObjectName(QStringLiteral("FindAction"));
    button->setIcon(QIcon(QStringLiteral(":/vn/icons/%1.svg").arg(icon)));
    button->setIconSize({16, 16});
    button->setFixedSize(22, 22);
    button->setToolTip(tip);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

void FindBar::setReplaceVisible(bool on)
{
    m_replaceRow->setVisible(on);
    m_toggleReplace->setIcon(QIcon(on ? QStringLiteral(":/vn/icons/chevron-down-dark.svg")
                                      : QStringLiteral(":/vn/icons/chevron-right-dark.svg")));
    adjustSize();
}

search::Options FindBar::options() const
{
    return {m_find->text(), m_caseOption->isChecked(), m_wordOption->isChecked(), m_regexOption->isChecked()};
}

QString FindBar::query() const
{
    return m_find->text();
}

void FindBar::setQuery(const QString &text)
{
    m_find->setText(text);
    research();
}

void FindBar::open(bool replace)
{
    const QTextCursor cursor = m_view->textCursor();
    const QString selected = cursor.selectedText();
    if (!selected.isEmpty() && !selected.contains(QChar::ParagraphSeparator))
        m_find->setText(selected);
    m_searchStart = cursor.selectionStart();
    m_toggleReplace->setChecked(replace);
    show();
    raise();
    research();
    QLineEdit *field = replace && !m_find->text().isEmpty() ? m_replace : m_find;
    field->setFocus();
    field->selectAll();
}

void FindBar::close()
{
    remember(m_find);
    hide();
    m_researchTimer.stop();
    cancelSearch();
    m_waiting.clear();
    m_snapshot.clear();
    m_snapshotValid = false;
    m_selectAfterResearch = false;
    m_matches.clear();
    m_incremental = false;
    m_view->setSearchHighlights({}, -1);
    m_view->setFocus();
    Q_EMIT closed();
}

QTextCursor FindBar::cursorFor(search::Range range) const
{
    QTextCursor cursor(m_view->document());
    cursor.setPosition(range.start);
    cursor.setPosition(range.end, QTextCursor::KeepAnchor);
    return cursor;
}

void FindBar::cancelSearch()
{
    if (m_job)
        m_job->cancel = true;
    m_job.reset();
    m_busyTimer.stop();
}

void FindBar::research()
{
    m_researchTimer.stop();
    cancelSearch();
    const search::Options now = options();
    if (m_incremental && m_patchedEdits > 0 && m_scope.isNull() && now.pattern == m_matchOptions.pattern
        && now.caseSensitive == m_matchOptions.caseSensitive && now.wholeWord == m_matchOptions.wholeWord
        && now.regex == m_matchOptions.regex) {
        m_patchedEdits = 0;
        applyMatches(m_matches);
        return;
    }
    startSearch(search::maxMatches, false);
}

void FindBar::startSearch(int limit, bool replaceAll)
{
    const search::Compiled query(options());
    const bool valid = query.isValid();
    // Re-polishing restyles the whole bar, so only do it when the state flips.
    if (m_findField->property("error").toBool() == valid) {
        m_findField->setProperty("error", !valid);
        m_findField->style()->unpolish(m_findField);
        m_findField->style()->polish(m_findField);
    }

    m_incremental = false;
    const int scopeStart = m_scope.isNull() ? -1 : m_scope.selectionStart();
    const int scopeEnd = m_scope.isNull() ? -1 : m_scope.selectionEnd();
    QTextDocument *document = m_view->document();
    if (!valid || query.options().pattern.isEmpty() || document->characterCount() <= asyncThreshold) {
        ++m_fullSearches;
        QList<search::Range> matches = search::findAll(document, query, scopeStart, scopeEnd, limit);
        if (replaceAll) {
            replaceMatches(matches, options(), m_replace->text(), m_preserveCaseOption->isChecked());
        } else {
            rememberForPatching(query.options(), limit, matches);
            applyMatches(std::move(matches));
        }
        return;
    }

    // Search a snapshot on a worker. The raw text is one copy of the
    // document's text, shared copy-on-write with the worker.
    auto job = std::make_shared<Job>();
    job->revision = m_revision;
    job->options = query.options();
    if (!m_snapshotValid) {
        m_snapshot = document->toRawText();
        m_snapshotValid = true;
    }
    job->text = m_snapshot;
    job->scopeStart = scopeStart;
    job->scopeEnd = scopeEnd;
    job->limit = limit;
    job->replaceAll = replaceAll;
    job->replacement = m_replace->text();
    job->preserveCase = m_preserveCaseOption->isChecked();
    auto promise = std::make_shared<QPromise<void>>();
    promise->start();
    m_jobWatcher.setFuture(promise->future());
    m_job = job;
    m_busyTimer.start();
    ++m_fullSearches;
    searchPool().start([job, promise] {
        // Compile here: a QRegularExpression is cheap to build and this keeps
        // every use of it on one thread.
        const search::Compiled compiled(job->options);
        job->matches = search::findAllInText(std::move(job->text), compiled, job->scopeStart, job->scopeEnd,
                                             &job->cancel, job->limit);
        job->done.store(true, std::memory_order_release);
        promise->finish();
    });
}

void FindBar::finishSearch()
{
    // Also called for searches that were cancelled meanwhile: only the
    // current one counts.
    if (!m_job || !m_job->done.load(std::memory_order_acquire))
        return;
    const std::shared_ptr<Job> job = std::move(m_job);
    m_job.reset();
    m_busyTimer.stop();
    if (job->revision != m_revision) {
        research();
        return;
    }
    if (job->replaceAll)
        replaceMatches(job->matches, job->options, job->replacement, job->preserveCase);
    else {
        rememberForPatching(job->options, job->limit, job->matches);
        if (job->scopeStart >= 0)
            m_incremental = false;
        applyMatches(job->matches);
    }
}

void FindBar::rememberForPatching(const search::Options &options, int limit, const QList<search::Range> &matches)
{
    // Only a whole-document search that was not cut short can be patched.
    m_incremental = m_scope.isNull() && limit == search::maxMatches && matches.size() < limit
                    && !options.pattern.isEmpty();
    m_matchOptions = options;
    m_patchedEdits = 0;
}

void FindBar::applyMatches(QList<search::Range> matches)
{
    m_matches = std::move(matches);

    // The current match is the first one at or after the search start.
    m_current = m_matches.isEmpty() ? -1 : 0;
    const QTextCursor caret = m_view->textCursor();
    const int start = caret.hasSelection() ? caret.selectionStart() : m_searchStart;
    const auto first = std::lower_bound(m_matches.begin(), m_matches.end(), start,
                                        [](const search::Range &r, int pos) { return r.start < pos; });
    if (first != m_matches.end())
        m_current = int(first - m_matches.begin());
    m_view->setSearchHighlights(m_matches, m_current);
    updateCount();

    if (m_selectAfterResearch) {
        m_selectAfterResearch = false;
        if (!m_matches.isEmpty())
            selectMatch(m_current);
    }
    runPending();
}

void FindBar::runWhenReady(std::function<void()> action)
{
    // A keystroke or edit that has not yet triggered its search.
    if (m_researchTimer.isActive())
        research();
    if (m_job || m_runningWaiting) {
        m_waiting.append(std::move(action));
        return;
    }
    action();
}

void FindBar::runPending()
{
    if (m_runningWaiting)
        return;
    m_runningWaiting = true;
    // An action may start another search, which the rest wait for.
    while (!m_waiting.isEmpty() && !m_job && !m_researchTimer.isActive()) {
        const std::function<void()> action = m_waiting.takeFirst();
        action();
    }
    m_runningWaiting = false;
}

void FindBar::updateCount()
{
    QString text;
    if (m_find->text().isEmpty())
        text.clear();
    else if (m_matches.isEmpty())
        text = tr("No results");
    else if (m_matches.size() >= search::maxMatches)
        text = tr("%1 of %2+").arg(m_current + 1).arg(search::maxMatches);
    else
        text = tr("%1 of %2").arg(m_current + 1).arg(m_matches.size());
    m_count->setText(text);
    const bool empty = !m_find->text().isEmpty() && m_matches.isEmpty();
    if (m_count->property("empty").toBool() != empty) {
        m_count->setProperty("empty", empty);
        m_count->style()->unpolish(m_count);
        m_count->style()->polish(m_count);
    }
}

void FindBar::selectMatch(int index)
{
    if (index < 0 || index >= m_matches.size())
        return;
    m_current = index;
    m_view->setTextCursor(cursorFor(m_matches[index]));
    m_view->revealCaret();
    m_view->setSearchHighlights(m_matches, m_current);
    m_searchStart = m_matches[index].start;
    updateCount();
}

void FindBar::findNext()
{
    if (!isVisible())
        open(false);
    step(true);
}

void FindBar::findPrevious()
{
    if (!isVisible())
        open(false);
    step(false);
}

void FindBar::step(bool forward)
{
    runWhenReady([this, forward] { stepNow(forward); });
}

void FindBar::stepNow(bool forward)
{
    remember(m_find);
    if (m_matches.isEmpty())
        return;
    const QTextCursor caret = m_view->textCursor();
    const int caretStart = caret.selectionStart();
    const int count = int(m_matches.size());
    int target = forward ? 0 : count - 1;
    // Matches are sorted by start, so both searches are binary.
    if (forward) {
        // Next match after the caret; wraps to the first.
        const auto it = std::partition_point(m_matches.begin(), m_matches.end(), [&](const search::Range &r) {
            return !(r.start > caretStart || (r.start == caretStart && !caret.hasSelection()));
        });
        if (it != m_matches.end())
            target = int(it - m_matches.begin());
    } else {
        // Last match before the caret; wraps to the last.
        const auto it = std::lower_bound(m_matches.begin(), m_matches.end(), caretStart,
                                         [](const search::Range &r, int pos) { return r.start < pos; });
        if (it != m_matches.begin())
            target = int(it - m_matches.begin()) - 1;
    }
    selectMatch(target);
}

void FindBar::findSelection(bool forward)
{
    const QString seed = m_view->searchSeedText();
    if (!seed.isEmpty())
        m_find->setText(seed);
    if (m_find->text().isEmpty()) {
        // Nothing to search for: show the bar to type a query.
        open(false);
        return;
    }
    const bool shown = isVisible();
    research();
    runWhenReady([this, forward, shown] {
        stepNow(forward);
        if (!shown)
            m_view->setSearchHighlights({}, -1);
    });
}

void FindBar::selectAllMatches()
{
    runWhenReady([this] { selectAllMatchesNow(); });
}

void FindBar::selectAllMatchesNow()
{
    if (m_matches.isEmpty())
        return;
    remember(m_find);
    // (As numbers: a document that has held thousands of cursors at once
    // stays slower to edit.)
    QList<TextView::CaretRange> carets;
    carets.reserve(m_matches.size());
    for (const search::Range &match : std::as_const(m_matches))
        carets.append({match.start, match.end});
    m_view->setCaretRanges(carets, qMax(0, m_current));
    m_view->revealCaret();
    m_view->setFocus();
}

void FindBar::replaceOne()
{
    runWhenReady([this] { replaceOneNow(); });
}

void FindBar::replaceOneNow()
{
    if (m_view->isReadOnly() || m_matches.isEmpty())
        return;
    remember(m_replace);
    const QTextCursor caret = m_view->textCursor();
    // Replace the selected match if the selection is one, then move on.
    for (const search::Range &match : std::as_const(m_matches)) {
        if (match.start == caret.selectionStart() && match.end == caret.selectionEnd()) {
            QTextCursor edit = cursorFor(match);
            edit.insertText(search::replacementFor(m_view->document(), options(), match, m_replace->text(),
                                                   m_preserveCaseOption->isChecked()));
            m_view->setTextCursor(edit);
            research();
            break;
        }
    }
    findNext();
}

void FindBar::replaceAll()
{
    runWhenReady([this] { replaceAllNow(); });
}

void FindBar::replaceAllNow()
{
    if (m_view->isReadOnly() || m_matches.isEmpty())
        return;
    remember(m_replace);
    // The list stops at maxMatches (the counter and the highlights do), but
    // Replace All must not: with more than that, search again without the
    // limit, on the worker for a big document.
    if (m_matches.size() >= search::maxMatches) {
        cancelSearch();
        startSearch(search::noLimit, true);
        return;
    }
    replaceMatches(m_matches, options(), m_replace->text(), m_preserveCaseOption->isChecked());
}

void FindBar::replaceMatches(const QList<search::Range> &matches, const search::Options &options,
                             const QString &replacement, bool preserveCase)
{
    if (!matches.isEmpty()) {
        const search::Compiled query(options);
        // Compute every replacement first: regex groups need the original text.
        QStringList replacements;
        replacements.reserve(matches.size());
        search::LineText line;
        for (const search::Range &match : matches)
            replacements.append(search::replacementFor(m_view->document(), query, match, replacement, preserveCase, &line));
        // Back to front with one cursor, so earlier positions stay valid and Qt
        // only adjusts that single cursor.
        QTextCursor edit(m_view->document());
        edit.beginEditBlock();
        for (int i = int(matches.size()) - 1; i >= 0; --i) {
            edit.setPosition(matches[i].start);
            edit.setPosition(matches[i].end, QTextCursor::KeepAnchor);
            TextView::insertText(edit, replacements[i]); // (The views' carets move with it.)
        }
        edit.endEditBlock();
    }
    research();
}

void FindBar::remember(QLineEdit *edit)
{
    const QString text = edit->text();
    if (text.isEmpty())
        return;
    QStringList &list = history(edit == m_replace);
    list.removeAll(text);
    list.prepend(text);
    while (list.size() > historyLimit)
        list.removeLast();
    m_historyIndex = -1;
}

void FindBar::recall(QLineEdit *edit, int direction)
{
    const QStringList &list = history(edit == m_replace);
    if (list.isEmpty())
        return;
    m_historyIndex = qBound(-1, m_historyIndex + direction, int(list.size()) - 1);
    edit->setText(m_historyIndex < 0 ? QString() : list.at(m_historyIndex));
    edit->selectAll();
    if (edit == m_find)
        research();
}

bool FindBar::eventFilter(QObject *watched, QEvent *event)
{
    auto *edit = qobject_cast<QLineEdit *>(watched);
    if (!edit)
        return QFrame::eventFilter(watched, event);

    if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
        QWidget *field = edit->parentWidget();
        field->setProperty("focused", event->type() == QEvent::FocusIn);
        field->style()->unpolish(field);
        field->style()->polish(field);
        return false;
    }
    if (event->type() == QEvent::ShortcutOverride) {
        // The option toggles (Alt+C ...) win over window shortcuts such as
        // Format > Task List.
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->modifiers() & ~Qt::KeypadModifier) == Qt::AltModifier
            && (key->key() == Qt::Key_C || key->key() == Qt::Key_W || key->key() == Qt::Key_R
                || key->key() == Qt::Key_P)) {
            event->accept();
            return true;
        }
        return false;
    }
    if (event->type() != QEvent::KeyPress)
        return false;

    auto *key = static_cast<QKeyEvent *>(event);
    const auto mods = key->modifiers() & ~Qt::KeypadModifier;
    if (mods == Qt::AltModifier) {
        switch (key->key()) {
        case Qt::Key_C:
            m_caseOption->toggle();
            return true;
        case Qt::Key_W:
            m_wordOption->toggle();
            return true;
        case Qt::Key_R:
            m_regexOption->toggle();
            return true;
        case Qt::Key_P:
            m_preserveCaseOption->toggle();
            return true;
        default:
            break;
        }
    }
    switch (key->key()) {
    case Qt::Key_Escape:
        close();
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (mods == Qt::AltModifier) {
            selectAllMatches();
        } else if (edit == m_replace) {
            if (mods == (Qt::ControlModifier | Qt::AltModifier))
                replaceAll();
            else
                replaceOne();
        } else if (mods & Qt::ShiftModifier) {
            findPrevious();
        } else {
            findNext();
        }
        return true;
    case Qt::Key_Up:
        recall(edit, 1);
        return true;
    case Qt::Key_Down:
        recall(edit, -1);
        return true;
    default:
        return false;
    }
}

} // namespace vn
