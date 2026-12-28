// The Print window's choices as data: what a print settings file holds and
// what the window starts from.
//
// Each print of a document is kept with its choices in the document's layout
// folder (layouts/PrintRecords.h). Before that, they were in print settings
// files beside it, "<file name>.v<N>.vnprint" (notes.md.v0.vnprint, ...):
// still read, but the app writes none any more. The last choices used are
// also remembered in Settings (print/...), as the window's "Defaults".
//
// The format of both (version 1): an object with "format" set to formatName and
// "version" to the schema's version, then a group of choices for each part
// of the window ("pages", "headerFooter", "text", "markdown",
// "figuresAndTables", "textSizes", "code", "equations", "pageBreaks",
// "footnotes", "other"), and "items": per figure and per table choices
// (kept as read and written back; see PrintSettings::items). A value
// missing or not understood keeps its default, so newer files load in older
// versions and the other way round.
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace vn::print {

enum class LinkAddresses { None, After, Footnotes };
enum class Captions { Description, None };
enum class CodeLines { Wrap, Shrink, Cut };
enum class WideEquations { Shrink, Sideways };
enum class FootnotePlace { PageBottom, End };
enum class FrontMatter { Visual, Hide, Table };

// Choices for one figure (a picture or a Mermaid diagram) or table: the
// Figures and Tables tab. Each starts "as set for all" (the Page and Text
// tab's choices and the automatic rules) and may be set for the item alone.
// Kept in PrintSettings::items by id (MarkdownSource::Item::id).
enum class FigureWidth {
    Automatic, // As in the Visual view if the user sized it there, else fitted to the line
    Percent,   // ItemChoices::widthPercent of the line
    Full,      // The whole line
};
enum class FigurePlace { InText, Top, Bottom, OwnPage };
enum class TextAround {
    Automatic, // Wrapped on the right if narrow and "Wrap text around narrow pictures" is on
    None,
    WrapRight, // Wrapped, the picture on the right
    WrapLeft,
};
// Figures: Left, Centre, Right (Automatic: pictures left, diagrams centred).
// Tables: Centre (on the page) or Left (Automatic: left while a table fits
// the column, centred on the page once it grows into the margins).
enum class ItemAlign { Automatic, Left, Centre, Right };
enum class DiagramColours {
    Automatic, // Light, for paper
    Visual,    // As the Visual view's theme for diagrams
};
enum class TableFit {
    Automatic,  // Fits, else into the margins, else smaller, else sideways, else split
    Shrink,     // Smaller to fit the line (as small as it takes)
    Sideways,   // Its own sideways page
    Split,      // Its columns over pages, the first column repeated
};
enum class ColumnWidths { Automatic, Equal };

// Pictures that stand together (figures::pictureGroups), for all of them or
// for one group.
enum class PicturesOnPaper {
    FullSize,    // Each as if it stood alone, one below the other
    LargeEnough, // Side by side while each stays large enough to be read
    SideBySide,  // Side by side, as many as take the least paper
};
enum class GroupSpace { Narrow, Normal, Wide }; // Between its pictures

struct ItemChoices
{
    QString id;
    // Caption and number.
    std::optional<bool> number;     // Unset: as for all (PrintSettings::numberFigures)
    std::optional<QString> caption; // Unset: from the document (figures); empty: none
    // Figures.
    FigureWidth width = FigureWidth::Automatic;
    int widthPercent = 50; // 5 to 100
    FigurePlace where = FigurePlace::InText;
    TextAround around = TextAround::Automatic;
    ItemAlign align = ItemAlign::Automatic;
    DiagramColours colours = DiagramColours::Automatic;
    // Tables.
    TableFit fit = TableFit::Automatic;
    bool growIntoMargins = true;
    qreal marginLimit = 10;  // Millimetres from the paper's edge it may grow to
    qreal smallestText = 0;  // Points; 0: the document's (TextSizes::smallestTable)
    ColumnWidths columnWidths = ColumnWidths::Automatic;
    bool repeatHeader = true; // On each page it goes on to
    // A picture of a group: taken out of it, it prints on its own. (In its
    // group its width is a part of its row's.)
    bool outOfGroup = false;
    // A group ("group-..."), which also has a caption and number, a width,
    // where and align.
    std::optional<PicturesOnPaper> together; // Unset: as for all (PrintSettings::picturesTogether)
    int perRow = 0;                          // Pictures in a row, 1 to 6; 0: automatic
    bool sameHeight = true;                  // In a row; else the same width
    GroupSpace space = GroupSpace::Normal;
    bool letters = true; // (a), (b), ... under them
    // The ids of its pictures in the order they print; empty: the document's.
    QStringList order;
    // The ids of its pictures, so that it is found again when some were
    // added or taken out. No choice by itself.
    QStringList members;
    bool operator==(const ItemChoices &) const = default;

    // Only what differs from the defaults is written; reading, a value
    // missing or not understood keeps its default.
    QJsonObject toJson() const;
    static ItemChoices fromJson(const QJsonObject &json);
    bool isDefault() const;
};

// Text sizes for printing a Markdown file as the Visual view shows it, in
// points.
struct TextSizes
{
    qreal body = 0;    // 0: the Visual view's text size
    // The other sizes follow the body text, in the proportions the Visual
    // view gives them; else they are as set here.
    bool scale = true;
    qreal heading1 = 0;
    qreal heading2 = 0;
    qreal heading3 = 0;
    qreal heading4 = 0; // Headings 4 to 6
    qreal code = 0;
    qreal table = 0;
    qreal footnote = 0; // Footnotes and captions
    qreal headerFooter = 0;
    // The least a table that is too wide is shrunk to (never scaled).
    qreal smallestTable = 7;
    bool operator==(const TextSizes &) const = default;

    // The body text's size, and with scale the others from it (as the Visual
    // view sizes them, times the body's size over its own); without scale
    // the others as set (those not set from the body's).
    TextSizes resolved() const;
    // The Visual view's text size and code size (theme::textFont, editorFont).
    static qreal visualBody();
    static qreal visualCode();
    // What the header and footer are at the Visual view's text size.
    static constexpr qreal headerFooterPoints = 8;
};

struct PrintSettings
{
    // Page and Text: Pages, Paper, Orientation, Margins.
    QString range = QStringLiteral("all"); // "all" | "currentPage" | "selection" | "custom"
    QString customPages;                   // "1-3, 5"
    QString paper;                         // QPageSize::key(); empty: the printer's or the locale's
    QString orientation = QStringLiteral("portrait"); // "portrait" | "landscape"
    QString margins = QStringLiteral("normal");       // marginsId()
    // Header and footer: headerId(), footerId().
    QString header = QStringLiteral("fileNameAndDate");
    QString footer = QStringLiteral("pageOfTotal");
    // Text printed as text (plain-text files, Markdown printed as its source).
    bool lineNumbers = true;
    bool wrap = true;
    int fontSize = 10; // Points
    // Markdown.
    bool sourceText = false; // Print the source text, not as the Visual view shows it
    int columns = 1;
    LinkAddresses linkAddresses = LinkAddresses::None;
    bool justifyText = false; // Both edges of paragraphs straight
    // Figures and tables.
    bool numberFigures = false; // Figure 1, Table 1
    Captions captions = Captions::Description;
    bool mentionMoved = true; // "(Figure N)" where a figure moved away (with numbers)
    bool wrapNarrow = true;   // Text around narrow pictures
    PicturesOnPaper picturesTogether = PicturesOnPaper::FullSize;
    TextSizes sizes;
    // Code and More: code blocks.
    CodeLines codeLines = CodeLines::Wrap;
    bool codeLineNumbers = false;
    bool codeColors = true; // As in the Visual view; false: black and white
    bool codeShading = true;
    // Equations.
    bool numberEquations = false;
    WideEquations wideEquations = WideEquations::Shrink;
    // Page breaks.
    bool breakBeforeTopHeading = false;
    bool breakAtRules = false;
    bool avoidSingleLines = true;
    // The space between blocks stretches and shrinks a little to fill pages
    // (MarkdownSource::Options::fitPages).
    bool fitPages = true;
    FootnotePlace footnotes = FootnotePlace::End;
    // Other.
    FrontMatter frontMatter = FrontMatter::Visual;
    bool taskBoxes = true; // Show ticks; false: hide the boxes
    // Choices for single figures and tables: objects, each naming its item
    // ("id"), as ItemChoices::toJson writes them (what this version does not
    // know is kept as read). Those of items the document does not have are
    // kept too, and ignored.
    QJsonArray items;
    QList<ItemChoices> itemChoices() const;
    // Replaces the item's choices (by id), keeping what else its object
    // holds; choices all at their defaults take the item out.
    void setItemChoices(const ItemChoices &choices);

    bool operator==(const PrintSettings &) const = default;

    static constexpr int version = 1;
    static constexpr char formatName[] = "visual-notepad-print-settings";
    // More items than this: not print settings (a file of thousands of
    // figures and tables has a few thousand at most).
    static constexpr qsizetype mostItems = 20000;
    QJsonObject toJson() const;
    // The choices in `json`; nullopt (and why in *error) if it is not print
    // settings at all.
    static std::optional<PrintSettings> fromJson(const QJsonObject &json, QString *error = nullptr);

    // As last used (Settings): the header is a Markdown file's own choice.
    static PrintSettings lastUsed(bool markdown);
    // What the app starts from before anything is remembered: the defaults of
    // the print keys in Settings (a Markdown file's header is its own).
    static PrintSettings builtInDefaults(bool markdown);
    void remember(bool markdown) const;
};

// The ids of the choices, as in the file ("none" | "after" | "footnotes", ...).
QString linkAddressesId(LinkAddresses value);
QString codeLinesId(CodeLines value);
QString frontMatterId(FrontMatter value);
QString picturesTogetherId(PicturesOnPaper value);
PicturesOnPaper picturesTogetherFrom(const QString &id);

// The ready-made sets at the top of the Print window: each is a choice of
// how pictures that stand together print, the columns and the margins.
enum class PrintSet { LargePictures, Balanced, SavePaper };
inline constexpr PrintSet printSets[] = {PrintSet::LargePictures, PrintSet::Balanced, PrintSet::SavePaper};
PrintSettings withSet(PrintSettings settings, PrintSet set);
// The set those three choices are (nullopt: none).
std::optional<PrintSet> setOf(const PrintSettings &settings);

// Print settings files beside a document (from before the records of prints).
struct SettingsFile
{
    int version = 0;
    QString path;
};
// "<dir>/<file name>.v<version>.vnprint".
QString settingsFilePath(const QString &documentPath, int version);
// The document's settings files, newest (highest version) first.
QList<SettingsFile> settingsFiles(const QString &documentPath);
// For tests: the app writes no such files any more. Written whole or not at
// all (ReplacingFile): an existing file is kept as it was if writing fails.
// Never through a link (false). Nor settings readSettingsFile would refuse
// (over mostSettingsFileBytes, or over PrintSettings::mostItems items):
// false, and why in *error.
bool writeSettingsFile(const QString &path, const PrintSettings &settings, QString *error = nullptr);
// Only a file (never a FIFO or a device, which could block) of at most
// mostSettingsFileBytes. `schemaVersion`: the file's "version".
std::optional<PrintSettings> readSettingsFile(const QString &path, QString *error = nullptr,
                                              int *schemaVersion = nullptr);
inline constexpr qint64 mostSettingsFileBytes = 4 * 1024 * 1024;
inline constexpr char settingsSuffix[] = ".vnprint";

} // namespace vn::print
