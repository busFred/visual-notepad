// The LaTeX algorithms of a Markdown document that stand straight in the text
// (\begin{algorithm} without a code block around it). They show as plain text,
// as in other editors; the bar of DocumentTab offers to put them in a code
// block, where they are typeset.
//
// One of these serves every tab of a file. It looks only when a tab asks
// (refresh()), and typing in a document without "\begin{algorithm" costs a
// look at the few characters around the edit.
#pragma once

#include <QList>
#include <QObject>
#include <QTimer>

class QTextDocument;

namespace vn {

class BareAlgorithms : public QObject
{
    Q_OBJECT

public:
    // How long typing has to pause before it looks again.
    static constexpr int delay = 400;
    // Longer texts are looked through on a worker thread (see
    // MarkdownModel::backgroundParseChars), and very long ones not at all.
    static constexpr qsizetype backgroundChars = 256 * 1024;
    static constexpr qsizetype mostChars = 8 * 1024 * 1024;

    explicit BareAlgorithms(QTextDocument *document, QObject *parent = nullptr);

    // How many there are, as last looked; 0 once dismissed.
    int count() const { return m_dismissed ? 0 : int(m_found.size()); }
    // Looks again if the text changed since; a long text's answer comes later
    // (changed()).
    void refresh();
    // Puts each in a ```pseudocode block, as one undo step. The carets of all
    // views stay at their text.
    void putInCodeBlocks();
    // "Not Now": none are reported any more, for as long as the file is open.
    void dismiss();
    // How often the core parsed the text for this; for tests.
    static int parseCount();

Q_SIGNALS:
    void changed();
    // Typing paused after an edit that may have changed the answer; a tab
    // that shows it calls refresh().
    void due();

private:
    struct Found
    {
        int first; // Lines.
        int last;
        int fence; // Backticks.
        bool operator==(const Found &) const = default;
    };
    struct Look
    {
        bool mentioned = false;
        QList<Found> found;
    };
    static Look look(QString text);
    void edited(int from, int added);
    void apply(const Look &look);

    QTextDocument *m_doc;
    QTimer m_timer;
    QList<Found> m_found;
    bool m_mayMention = true; // The text may have "\begin{algorithm" in it.
    bool m_stale = true;      // m_found is of an older text.
    bool m_running = false;   // A worker is looking.
    bool m_dismissed = false;
    quint64 m_serial = 0;     // Counts edits.
};

} // namespace vn
