// Following a file another program is writing: when the text goes on at its
// end and the end was on the screen, the view moves on to show the new end.
// Anywhere else it stays where it is. DocumentTab says when a reload starts
// and when it is done; the last one's end is still wanted (m_following) while
// what it brought gets its real height (a parse, a picture on its way), until
// the user goes somewhere else or edits.
#include "TextView.h"

#include "TextViewColumns.h"

#include <QScrollBar>
#include <QTextBlock>

#include <utility>

namespace vn {

// The last line that is not blank, or -1.
int TextView::lastTextLine() const
{
    QTextBlock block = m_doc->lastBlock();
    while (block.isValid() && block.text().trimmed().isEmpty())
        block = block.previous();
    return block.isValid() ? block.blockNumber() : -1;
}

int TextView::lastTextRow()
{
    return lastTextLine();
}

// The distance from the viewport's top to the foot of the last text; what is
// above the viewport counts as at its top. Farther down than a line below the
// viewport, it is only said to be there.
qreal TextView::textEndY(int last)
{
    qreal y = firstRowY();
    const int enough = viewport()->height() + m_lineHeight;
    for (int r = m_topRow; r <= last && y <= enough; r = nextRowWithHeight(r + 1))
        y += rowHeight(r);
    return y;
}

bool TextView::showsTextEnd()
{
    const int last = lastTextRow();
    if (last < 0)
        return true;
    if (m_columnsOn) {
        const md::Screen &screen = columnsScreen();
        const md::Position end{last, qMax(0, m_columns->rows.height(last) - m_lineHeight)};
        return screen.atEnd || screen.start > end || m_columns->flow.shows(end);
    }
    ensureShownMeasured();
    // (A sliver of the last line may be cut off: it still reads.)
    return last < m_topRow || textEndY(last) <= viewport()->height() + m_lineHeight / 4.0;
}

void TextView::showTextEnd()
{
    const int last = lastTextRow();
    if (last < 0)
        return;
    if (LineLayout *layout = row(last).rendered ? nullptr : layoutForLine(row(last).firstLine))
        layout->settleAround(layout->length()); // (A very long line is measured where it shows.)
    if (m_columnsOn) {
        if (columnsScreen().empty())
            return;
        Columns &c = *m_columns;
        const md::Position end{last, qMax(0, c.rows.height(last) - m_lineHeight)};
        const md::Screen before = c.flow.screen();
        if (c.flow.shows(end) || c.flow.showEnd(end, m_caretMove).start == before.start)
            return;
        const bool following = m_following;
        columnsMoved(keepColumnOffsets(before));
        m_following = following;
        return;
    }
    ensureShownMeasured();
    // Again if the scroll bar came in with this text and the lines wrap at
    // another width now.
    for (int pass = 0; pass < 3; ++pass) {
        const int height = viewport()->height();
        if (last < m_topRow || textEndY(last) <= height)
            break;
        // A little air under it: the blank line most files end with.
        const qreal air = row(last).rendered ? m_lineHeight / 2.0 : last + 1 < rowCount() ? m_lineHeight : 0;
        int top = last;
        qreal offset = rowHeight(last) + air - height;
        while (offset < 0 && top > 0) {
            top = previousRowWithHeight(top - 1);
            offset += rowHeight(top);
        }
        m_topRow = top;
        m_topOffset = qMax<qreal>(0, top == 0 ? offset + m_topMargin : offset);
        ensureShownMeasured(true);
        updateScrollBars();
    }
    viewport()->update();
}

bool TextView::canFollow() const
{
    // Not while a hand is on the text or the scroll bar.
    return !m_caretAway && !m_dragging && !verticalScrollBar()->isSliderDown();
}

void TextView::reloadStarting(bool mayFollow)
{
    m_reloading = true;
    // (A view never painted has shown no end to anybody.)
    m_followReload = mayFollow && m_painted && canFollow() && (m_following || showsTextEnd());
}

bool TextView::followReload(bool grew)
{
    m_reloading = false;
    m_following = grew && m_followReload;
    m_followReload = false;
    // Hidden, it goes there when it is next painted.
    m_followWhenPainted = m_following && !isVisible();
    if (m_following && isVisible())
        showTextEnd();
    return m_following;
}

void TextView::followIfDue()
{
    m_painted = true;
    if (std::exchange(m_followWhenPainted, false))
        showTextEnd();
}

void TextView::keepFollowing()
{
    if (m_following && isVisible() && canFollow())
        showTextEnd();
}

void TextView::viewMoved()
{
    stopFollowing();
    m_caretAway = false;
}

void TextView::stopFollowing()
{
    m_following = false;
    m_followWhenPainted = false;
}

void TextView::noteCaretForFollowing()
{
    // (Hidden, the caret is placed by the app: a session, a new tab.)
    m_caretAway = isVisible() && blockNumberOf(m_carets[m_primary].position) < lastTextLine();
    if (m_caretAway)
        stopFollowing();
}

} // namespace vn
