// Which picture is which, however the text around it changes: a picture by
// its address, a diagram by its code, and by which of those with the same
// address (or code) it is in the document. The sizes the user gives pictures
// are kept by that, in the view and beside the document (layouts/
// ReadingLayouts.h).
#pragma once

#include "vn_core_bridge/lib.h"

#include <QHash>
#include <QList>
#include <QMap>
#include <QString>

#include <span>
#include <string_view>

namespace vn {

// How large the user made figures, by their id (figures::pictureId or
// diagramId) and which one of that id it is, from 1: relative to the size
// that fits. Missing: 1. Of a whole document, or of one block.
using FigureScales = QHash<QString, QMap<int, qreal>>;

namespace figures {

// An attribute's value as written in HTML, its character references read.
QString attributeText(std::string_view raw);

// The same in any session and any version, and safe to write to a file that
// is sent to others: an address that names a place on this computer or on the
// network, or that holds a password, is there only as a hash ("p#...").
QString pictureId(const QString &address); // As in the HTML, its entities read: "p:img/a.png"
QString diagramId(const QString &code);    // "d:..."
// The one diagram of a diagram file: the same however it is edited.
QString documentDiagramId();

struct Found
{
    QString id;
    int offset = 0; // In the block's HTML; 0 for a diagram.
};
// The pictures of a block's HTML, or the diagram it is, in order. (Pictures
// carried in the text, data:, are not figures one can size.)
QList<Found> find(const core::Block &block);
QList<Found> findInHtml(std::string_view html);

} // namespace figures

// Where the figures of a document are.
class FigureIndex
{
public:
    // A place between figures: before what is at `offset` of block `block`.
    struct Place
    {
        int block = 0;
        int offset = 0;
        auto operator<=>(const Place &) const = default;
    };

    FigureIndex() = default;
    explicit FigureIndex(std::span<const core::Block> blocks);

    // How many figures of this id there are, and how many before a place.
    int count(const QString &id) const { return int(m_places.value(id).size()); }
    int before(const QString &id, Place place) const;
    // Of a document's scales, those of the `found` figures of a block (or a
    // part of one) at `place`, counted from 1 in the block.
    FigureScales scalesAt(const FigureScales &scales, const QList<figures::Found> &found, Place place) const;

private:
    QHash<QString, QList<Place>> m_places; // In order.
};

} // namespace vn
