// Where the pictures of a group go (figures::pictureGroups): side by side in
// rows of one height, one large with the rest small under it, or equal tiles.
// Sizes in, rectangles out: no pictures, no painting. On the screen
// (layOut) and on paper (layOutOnPaper).
#pragma once

#include "FigureIndex.h"

#include <QRectF>
#include <QSizeF>

#include <functional>
#include <optional>
#include <vector>

namespace vn::together {

struct Options
{
    PicturesTogether together = PicturesTogether::SideBySide;
    qreal width = 600;     // Of the column.
    qreal lineHeight = 24; // Of the body text: what is comfortable depends on it.
    qreal mostHeight = 0;  // Of a picture (0: no limit).
    qreal size = 1;        // GroupChoice::size
    int large = 0;         // OneLarge: the picture shown large, from 0.
    // Where rows that do not fill the column stand: 0 left, 0.5 centred, 1 right.
    qreal align = 0;
    // How high the text under picture `index` is, `width` wide (0: none).
    std::function<qreal(int index, qreal width)> captionHeight;
};

struct Cell
{
    QRectF picture; // Where all of it is drawn...
    QRectF box;     // ... and what of that shows: less, of a tile.
    QRectF caption; // Under it; null: none.
    int row = 0;
};

struct Row
{
    qreal top = 0;
    qreal bottom = 0; // Without the space after it.
    int first = 0;    // Its cells.
    int last = 0;
};

struct Layout
{
    std::vector<Cell> cells; // One a picture (OneLarge: the small ones).
    std::vector<Row> rows;
    // OneLarge: the picture shown above them, and its text under them all.
    // (The room of the large one is the same whichever is shown, so that
    // the small ones stay under the pointer that goes through them.)
    QRectF large;
    QRectF largeCaption;
    qreal height = 0;
};

// `own`: the size of each picture; an empty one is not known (not loaded,
// broken) and gets a place of an ordinary shape.
Layout layOut(const std::vector<QSizeF> &own, const Options &options);

// The next smaller (direction -1) or larger (1) Options::size that shows,
// none if there is none.
std::optional<qreal> nextSize(const std::vector<QSizeF> &own, const Options &options, int direction);

// On paper, where nothing can be enlarged by pointing at it: rows as wide as
// the group, whole pictures, their text whole under them. All in the same
// unit as the sizes.
struct PaperOptions
{
    qreal width = 600;      // Of the group.
    int perRow = 0;         // Pictures in a row; 0: as many as stay `least` large.
    bool sameHeight = true; // In a row; else they are equally wide.
    qreal gap = 13;         // Between two pictures, and between two rows...
    qreal captionGap = 8;   // ... and this more where the row above has text.
    qreal mostHeight = 0;   // Of a row with its text (0: no limit).
    qreal align = 0;        // Of rows that are not full: 0 left, 0.5 centred, 1 right.
    bool enlarge = false;   // Pictures may be larger than they are, to fill the row.
    // With perRow 0: a picture stands beside others only if it is no smaller
    // than a square of this side (by area), or as large as it is alone.
    qreal least = 0;
    // The part of the row's pictures' width each one has by choice, from 0 to
    // 1; 0 (or none): what the others leave. 1: in a row of its own.
    std::vector<qreal> shares;
    std::function<qreal(int index, qreal width)> captionHeight; // As Options has it.
};
// The most pictures in a row, by choice or not.
constexpr int mostInPaperRow = 6;
// The least part of its row a picture keeps when others beside it get wider.
constexpr qreal leastShare = 0.1;
Layout layOutOnPaper(const std::vector<QSizeF> &own, const PaperOptions &options);

} // namespace vn::together
