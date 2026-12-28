// Where the pictures of a group go (figures::pictureGroups): side by side in
// rows of one height, one large with the rest small under it, or equal tiles.
// Sizes in, rectangles out: no pictures, no painting.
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

} // namespace vn::together
