// The space between two blocks shown one after the other, in the Visual
// view and on paper "As shown in Visual" (MarkdownPrint). As in VS Code's
// preview, where the blocks' margins collapse, it is the blocks' own: blank
// lines in the source add nothing (none, one or several give the same
// space), and none shows before the first block or after the last.
#pragma once

#include <QtGlobal>

namespace vn::spacing {

// The room one blank line between two blocks took before, which every two
// blocks get now: 0.6 of the body text's line height.
constexpr qreal blockGapFactor = 0.6;

// The space between a block and the next, for body text of this line height
// (in the layout's units). The one place it is set: a rule by the kinds of
// the two blocks goes here.
inline qreal betweenBlocks(qreal bodyLineHeight)
{
    return bodyLineHeight * blockGapFactor;
}

} // namespace vn::spacing
