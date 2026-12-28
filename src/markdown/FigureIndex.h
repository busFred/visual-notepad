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

#include <optional>
#include <span>
#include <string_view>

namespace vn {

// How large the user made figures, by their id (figures::pictureId or
// diagramId) and which one of that id it is, from 1: relative to the size
// that fits. Missing: 1. Of a whole document, or of one block.
using FigureScales = QHash<QString, QMap<int, qreal>>;

// How pictures that stand together are shown (see figures::pictureGroups).
enum class PicturesTogether { SideBySide, OneLarge, EqualTiles, OneBelowTheOther };
// As it is kept in the settings (key::picturesTogether) and in a layout file.
QString togetherName(PicturesTogether together);
std::optional<PicturesTogether> togetherFrom(const QString &name);

// What the user chose for one group of pictures.
struct GroupChoice
{
    std::optional<PicturesTogether> together; // None: as in Preferences.
    qreal size = 1; // Of the whole group, relative to the size that fits.
    int large = 1;  // OneLarge: the picture shown large, from 1.
    bool isDefault() const { return !together && size == 1 && large == 1; }
    bool operator==(const GroupChoice &) const = default;
};
// By the group's first picture: its id and which one of that id it is.
using GroupChoices = QHash<QString, QMap<int, GroupChoice>>;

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
// carried in the text, data:, are not figures one can size: only with
// `carried`.)
QList<Found> find(const core::Block &block);
QList<Found> findInHtml(std::string_view html, bool carried = false);

// One picture of a group.
struct GroupPicture
{
    int block = 0;  // The block it is in...
    int offset = 0; // ... and where, in the block's HTML: its <img> tag...
    int length = 0; // ... and how long that is.
    QString id;     // pictureId(); of one carried in the text, a hash of it.
    QString description; // Its alternative text, else its title; may be empty.
};
// Pictures that stand together: two or more with nothing but white space
// between them, in one paragraph or in paragraphs of their own one after the
// other (the blank lines between them are no blocks).
struct PictureGroup
{
    int firstBlock = 0;
    int lastBlock = 0;
    QList<GroupPicture> pictures; // In order.
};
// The groups of a document (or of any run of blocks), in order. It looks at
// the blocks alone, not at the pictures: that those of a line of badges are
// too small to be laid out as a group, only who draws them knows
// (RenderedBlock::isPictureGroup). Of more than mostTogether pictures the
// next ones make a group of their own.
QList<PictureGroup> pictureGroups(std::span<const core::Block> blocks);
constexpr int mostTogether = 200;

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
