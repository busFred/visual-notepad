#include "print/PrintSettings.h"
#include "print/ReplacingFile.h"

#include "Settings.h"
#include "markdown/BlockRenderer.h"
#include "Theme.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vn::print {

namespace {

template<typename E>
using Names = std::initializer_list<std::pair<E, const char *>>;

const Names<LinkAddresses> linkNames = {
    {LinkAddresses::None, "none"}, {LinkAddresses::After, "after"}, {LinkAddresses::Footnotes, "footnotes"}};
const Names<Captions> captionNames = {{Captions::Description, "description"}, {Captions::None, "none"}};
const Names<CodeLines> codeLineNames = {{CodeLines::Wrap, "wrap"}, {CodeLines::Shrink, "shrink"}, {CodeLines::Cut, "cut"}};
const Names<WideEquations> wideNames = {{WideEquations::Shrink, "shrink"}, {WideEquations::Sideways, "sideways"}};
const Names<FootnotePlace> footnoteNames = {{FootnotePlace::PageBottom, "pageBottom"}, {FootnotePlace::End, "end"}};
const Names<FrontMatter> frontMatterNames = {
    {FrontMatter::Visual, "visual"}, {FrontMatter::Hide, "hide"}, {FrontMatter::Table, "table"}};

template<typename E>
QString idOf(const Names<E> &names, E value)
{
    for (const auto &[e, name] : names) {
        if (e == value)
            return QLatin1String(name);
    }
    return QLatin1String(names.begin()->second);
}

// The value `json[key]` names, else `fallback`.
template<typename E>
E read(const QJsonObject &json, const char *key, const Names<E> &names, E fallback)
{
    const QString id = json.value(QLatin1String(key)).toString();
    for (const auto &[e, name] : names) {
        if (id == QLatin1String(name))
            return e;
    }
    return fallback;
}

bool readFlag(const QJsonObject &json, const char *key, bool fallback)
{
    const QJsonValue value = json.value(QLatin1String(key));
    return value.isBool() ? value.toBool() : fallback;
}

qreal readNumber(const QJsonObject &json, const char *key, qreal fallback, qreal least, qreal most)
{
    const QJsonValue value = json.value(QLatin1String(key));
    return value.isDouble() ? qBound(least, value.toDouble(), most) : fallback;
}

// Longest text a choice may be (a page range, a paper's name, a custom
// header), and a caption; longer is not understood (the default is kept).
constexpr qsizetype mostTextLength = 1000;
constexpr qsizetype mostCaptionLength = 10000;

QString readText(const QJsonObject &json, const char *key, const QString &fallback,
                 const QStringList &allowed = {})
{
    const QJsonValue value = json.value(QLatin1String(key));
    if (!value.isString() || value.toString().size() > mostTextLength
        || (!allowed.isEmpty() && !allowed.contains(value.toString())))
        return fallback;
    return value.toString();
}

QJsonObject group(const QJsonObject &json, const char *key)
{
    return json.value(QLatin1String(key)).toObject();
}

const Names<FigureWidth> figureWidthNames = {
    {FigureWidth::Automatic, "automatic"}, {FigureWidth::Percent, "percent"}, {FigureWidth::Full, "full"}};
const Names<FigurePlace> figurePlaceNames = {{FigurePlace::InText, "inText"},
                                             {FigurePlace::Top, "top"},
                                             {FigurePlace::Bottom, "bottom"},
                                             {FigurePlace::OwnPage, "ownPage"}};
const Names<TextAround> aroundNames = {{TextAround::Automatic, "automatic"},
                                       {TextAround::None, "none"},
                                       {TextAround::WrapRight, "wrapRight"},
                                       {TextAround::WrapLeft, "wrapLeft"}};
const Names<ItemAlign> alignNames = {
    {ItemAlign::Automatic, "automatic"}, {ItemAlign::Left, "left"}, {ItemAlign::Centre, "centre"}, {ItemAlign::Right, "right"}};
const Names<DiagramColours> colourNames = {{DiagramColours::Automatic, "paper"}, {DiagramColours::Visual, "visual"}};
const Names<TableFit> fitNames = {{TableFit::Automatic, "automatic"},
                                  {TableFit::Shrink, "shrink"},
                                  {TableFit::Sideways, "sideways"},
                                  {TableFit::Split, "split"}};
const Names<ColumnWidths> columnWidthNames = {{ColumnWidths::Automatic, "automatic"}, {ColumnWidths::Equal, "equal"}};
const Names<PicturesOnPaper> togetherNames = {{PicturesOnPaper::FullSize, "fullSize"},
                                             {PicturesOnPaper::LargeEnough, "whileLargeEnough"},
                                             {PicturesOnPaper::SideBySide, "sideBySide"}};
const Names<GroupSpace> spaceNames = {{GroupSpace::Narrow, "narrow"}, {GroupSpace::Normal, "normal"}, {GroupSpace::Wide, "wide"}};

// The ids of pictures (of a group, which has at most a few hundred).
QStringList readIds(const QJsonObject &json, const char *key)
{
    constexpr qsizetype most = 1000;
    QStringList ids;
    for (const QJsonValue &value : json.value(QLatin1String(key)).toArray()) {
        if (value.isString() && value.toString().size() <= mostTextLength && ids.size() < most)
            ids.append(value.toString());
    }
    return ids;
}

constexpr qreal leastPoints = 4;
constexpr qreal mostPoints = 96;

} // namespace

QJsonObject ItemChoices::toJson() const
{
    const ItemChoices d;
    QJsonObject json{{QStringLiteral("id"), id}};
    if (number)
        json.insert(QStringLiteral("number"), *number);
    if (caption)
        json.insert(QStringLiteral("caption"), *caption);
    const auto put = [&](const char *key, const auto &names, auto value, auto fallback) {
        if (value != fallback)
            json.insert(QLatin1String(key), idOf(names, value));
    };
    put("width", figureWidthNames, width, d.width);
    if (width == FigureWidth::Percent)
        json.insert(QStringLiteral("widthPercent"), widthPercent);
    put("where", figurePlaceNames, where, d.where);
    put("textAround", aroundNames, around, d.around);
    put("alignment", alignNames, align, d.align);
    put("diagramColours", colourNames, colours, d.colours);
    put("fit", fitNames, fit, d.fit);
    if (growIntoMargins != d.growIntoMargins)
        json.insert(QStringLiteral("growIntoMargins"), growIntoMargins);
    if (marginLimit != d.marginLimit)
        json.insert(QStringLiteral("marginLimitMm"), marginLimit);
    if (smallestText != d.smallestText)
        json.insert(QStringLiteral("smallestText"), smallestText);
    put("columnWidths", columnWidthNames, columnWidths, d.columnWidths);
    if (repeatHeader != d.repeatHeader)
        json.insert(QStringLiteral("repeatHeader"), repeatHeader);
    if (outOfGroup)
        json.insert(QStringLiteral("outOfGroup"), true);
    if (together)
        json.insert(QStringLiteral("together"), idOf(togetherNames, *together));
    if (perRow != d.perRow)
        json.insert(QStringLiteral("perRow"), perRow);
    if (sameHeight != d.sameHeight)
        json.insert(QStringLiteral("sameHeight"), sameHeight);
    put("space", spaceNames, space, d.space);
    if (letters != d.letters)
        json.insert(QStringLiteral("letters"), letters);
    if (!order.isEmpty())
        json.insert(QStringLiteral("order"), QJsonArray::fromStringList(order));
    if (!members.isEmpty())
        json.insert(QStringLiteral("pictures"), QJsonArray::fromStringList(members));
    return json;
}

ItemChoices ItemChoices::fromJson(const QJsonObject &json)
{
    ItemChoices c;
    c.id = json.value(QStringLiteral("id")).toString();
    if (const QJsonValue v = json.value(QStringLiteral("number")); v.isBool())
        c.number = v.toBool();
    if (const QJsonValue v = json.value(QStringLiteral("caption")); v.isString() && v.toString().size() <= mostCaptionLength)
        c.caption = v.toString();
    c.width = read(json, "width", figureWidthNames, c.width);
    c.widthPercent = int(readNumber(json, "widthPercent", c.widthPercent, 5, 100));
    c.where = read(json, "where", figurePlaceNames, c.where);
    c.around = read(json, "textAround", aroundNames, c.around);
    c.align = read(json, "alignment", alignNames, c.align);
    c.colours = read(json, "diagramColours", colourNames, c.colours);
    c.fit = read(json, "fit", fitNames, c.fit);
    c.growIntoMargins = readFlag(json, "growIntoMargins", c.growIntoMargins);
    c.marginLimit = readNumber(json, "marginLimitMm", c.marginLimit, 0, 100);
    c.smallestText = readNumber(json, "smallestText", c.smallestText, 0, mostPoints);
    if (c.smallestText > 0 && c.smallestText < leastPoints)
        c.smallestText = leastPoints;
    c.columnWidths = read(json, "columnWidths", columnWidthNames, c.columnWidths);
    c.repeatHeader = readFlag(json, "repeatHeader", c.repeatHeader);
    c.outOfGroup = readFlag(json, "outOfGroup", c.outOfGroup);
    if (const QString id = json.value(QStringLiteral("together")).toString(); !id.isEmpty()) {
        for (const auto &[value, name] : togetherNames) {
            if (id == QLatin1String(name))
                c.together = value;
        }
    }
    c.perRow = int(readNumber(json, "perRow", c.perRow, 0, 6));
    c.sameHeight = readFlag(json, "sameHeight", c.sameHeight);
    c.space = read(json, "space", spaceNames, c.space);
    c.letters = readFlag(json, "letters", c.letters);
    c.order = readIds(json, "order");
    c.members = readIds(json, "pictures");
    return c;
}

bool ItemChoices::isDefault() const
{
    ItemChoices d;
    d.id = id;
    if (width != FigureWidth::Percent)
        d.widthPercent = widthPercent; // (Only means something with Percent.)
    d.members = members;
    return *this == d;
}

QList<ItemChoices> PrintSettings::itemChoices() const
{
    QList<ItemChoices> result;
    for (const QJsonValue &value : items) {
        if (!value.isObject())
            continue;
        ItemChoices c = ItemChoices::fromJson(value.toObject());
        if (!c.id.isEmpty())
            result.append(c);
    }
    return result;
}

void PrintSettings::setItemChoices(const ItemChoices &choices)
{
    if (choices.id.isEmpty())
        return;
    // The keys this version writes; any others are kept.
    static const QStringList known = {QStringLiteral("number"),          QStringLiteral("caption"),
                                      QStringLiteral("width"),           QStringLiteral("widthPercent"),
                                      QStringLiteral("where"),           QStringLiteral("textAround"),
                                      QStringLiteral("alignment"),       QStringLiteral("diagramColours"),
                                      QStringLiteral("fit"),             QStringLiteral("growIntoMargins"),
                                      QStringLiteral("marginLimitMm"),   QStringLiteral("smallestText"),
                                      QStringLiteral("columnWidths"),    QStringLiteral("repeatHeader"),
                                      QStringLiteral("outOfGroup"),      QStringLiteral("together"),
                                      QStringLiteral("perRow"),          QStringLiteral("sameHeight"),
                                      QStringLiteral("space"),           QStringLiteral("letters"),
                                      QStringLiteral("order"),           QStringLiteral("pictures")};
    QJsonObject merged;
    qsizetype at = -1;
    for (qsizetype i = 0; i < items.size(); ++i) {
        const QJsonObject object = items.at(i).toObject();
        if (object.value(QStringLiteral("id")).toString() == choices.id) {
            merged = object;
            at = i;
            break;
        }
    }
    for (const QString &key : known)
        merged.remove(key);
    const QJsonObject written = choices.toJson();
    for (auto it = written.begin(); it != written.end(); ++it)
        merged.insert(it.key(), it.value());
    const bool empty = choices.isDefault() && merged.size() == 1;
    if (at >= 0) {
        if (empty)
            items.removeAt(at);
        else
            items.replace(at, merged);
    } else if (!empty) {
        items.append(merged);
    }
}

QString linkAddressesId(LinkAddresses value)
{
    return idOf(linkNames, value);
}

QString codeLinesId(CodeLines value)
{
    return idOf(codeLineNames, value);
}

QString frontMatterId(FrontMatter value)
{
    return idOf(frontMatterNames, value);
}

QString picturesTogetherId(PicturesOnPaper value)
{
    return idOf(togetherNames, value);
}

PicturesOnPaper picturesTogetherFrom(const QString &id)
{
    return read(QJsonObject{{QStringLiteral("id"), id}}, "id", togetherNames, PicturesOnPaper::FullSize);
}

PrintSettings withSet(PrintSettings settings, PrintSet set)
{
    settings.picturesTogether = set == PrintSet::LargePictures ? PicturesOnPaper::FullSize
                                : set == PrintSet::Balanced    ? PicturesOnPaper::LargeEnough
                                                               : PicturesOnPaper::SideBySide;
    settings.columns = set == PrintSet::SavePaper ? 2 : 1;
    settings.margins = set == PrintSet::SavePaper ? QStringLiteral("narrow") : QStringLiteral("normal"); // marginsId()
    return settings;
}

std::optional<PrintSet> setOf(const PrintSettings &settings)
{
    for (const PrintSet set : printSets) {
        const PrintSettings as = withSet(settings, set);
        if (as.picturesTogether == settings.picturesTogether && as.columns == settings.columns && as.margins == settings.margins)
            return set;
    }
    return std::nullopt;
}

qreal TextSizes::visualBody()
{
    const qreal points = theme::textFont().pointSizeF();
    return points > 0 ? points : 11;
}

qreal TextSizes::visualCode()
{
    const qreal points = theme::editorFont().pointSizeF();
    return points > 0 ? points : 10;
}

TextSizes TextSizes::resolved() const
{
    TextSizes out = *this;
    const qreal visual = visualBody();
    out.body = body > 0 ? body : visual;
    const qreal factor = out.body / visual;
    const auto set = [&](qreal TextSizes::*size, qreal scaled) {
        if (scale || out.*size <= 0)
            out.*size = scaled;
    };
    // As the Visual view shows them (the style sheet's sizes,
    // BlockRenderer.h headingScale).
    set(&TextSizes::heading1, out.body * headingScale[0]);
    set(&TextSizes::heading2, out.body * headingScale[1]);
    set(&TextSizes::heading3, out.body * headingScale[2]);
    set(&TextSizes::heading4, out.body * headingScale[3]);
    set(&TextSizes::code, visualCode() * factor);
    set(&TextSizes::table, out.body);
    set(&TextSizes::footnote, out.body * 0.9);
    set(&TextSizes::headerFooter, headerFooterPoints * factor);
    if (out.smallestTable <= 0)
        out.smallestTable = 7;
    return out;
}

QJsonObject PrintSettings::toJson() const
{
    QJsonObject json;
    json.insert(QStringLiteral("format"), QLatin1String(formatName));
    json.insert(QStringLiteral("version"), version);
    json.insert(QStringLiteral("pages"), QJsonObject{{QStringLiteral("range"), range},
                                                     {QStringLiteral("custom"), customPages},
                                                     {QStringLiteral("paper"), paper},
                                                     {QStringLiteral("orientation"), orientation},
                                                     {QStringLiteral("margins"), margins}});
    json.insert(QStringLiteral("headerFooter"),
                QJsonObject{{QStringLiteral("header"), header}, {QStringLiteral("footer"), footer}});
    json.insert(QStringLiteral("text"), QJsonObject{{QStringLiteral("lineNumbers"), lineNumbers},
                                                    {QStringLiteral("wrap"), wrap},
                                                    {QStringLiteral("fontSize"), fontSize}});
    json.insert(QStringLiteral("markdown"),
                QJsonObject{{QStringLiteral("print"), sourceText ? QStringLiteral("source") : QStringLiteral("visual")},
                            {QStringLiteral("columns"), columns},
                            {QStringLiteral("linkAddresses"), idOf(linkNames, linkAddresses)},
                            {QStringLiteral("justifyText"), justifyText}});
    json.insert(QStringLiteral("figuresAndTables"),
                QJsonObject{{QStringLiteral("number"), numberFigures},
                            {QStringLiteral("captions"), idOf(captionNames, captions)},
                            {QStringLiteral("mentionMoved"), mentionMoved},
                            {QStringLiteral("wrapNarrow"), wrapNarrow},
                            {QStringLiteral("picturesTogether"), idOf(togetherNames, picturesTogether)}});
    QJsonObject textSizes{{QStringLiteral("body"), sizes.body},
                          {QStringLiteral("scale"), sizes.scale},
                          {QStringLiteral("smallestTable"), sizes.smallestTable}};
    if (!sizes.scale) {
        textSizes.insert(QStringLiteral("heading1"), sizes.heading1);
        textSizes.insert(QStringLiteral("heading2"), sizes.heading2);
        textSizes.insert(QStringLiteral("heading3"), sizes.heading3);
        textSizes.insert(QStringLiteral("heading4to6"), sizes.heading4);
        textSizes.insert(QStringLiteral("code"), sizes.code);
        textSizes.insert(QStringLiteral("table"), sizes.table);
        textSizes.insert(QStringLiteral("footnotes"), sizes.footnote);
        textSizes.insert(QStringLiteral("headerFooter"), sizes.headerFooter);
    }
    json.insert(QStringLiteral("textSizes"), textSizes);
    json.insert(QStringLiteral("code"), QJsonObject{{QStringLiteral("longLines"), idOf(codeLineNames, codeLines)},
                                                    {QStringLiteral("lineNumbers"), codeLineNumbers},
                                                    {QStringLiteral("colours"), codeColors ? QStringLiteral("visual")
                                                                                           : QStringLiteral("blackAndWhite")},
                                                    {QStringLiteral("shaded"), codeShading}});
    json.insert(QStringLiteral("equations"), QJsonObject{{QStringLiteral("number"), numberEquations},
                                                         {QStringLiteral("tooWide"), idOf(wideNames, wideEquations)}});
    json.insert(QStringLiteral("pageBreaks"), QJsonObject{{QStringLiteral("beforeTopHeading"), breakBeforeTopHeading},
                                                          {QStringLiteral("atRules"), breakAtRules},
                                                          {QStringLiteral("avoidSingleLines"), avoidSingleLines},
                                                          {QStringLiteral("fitPages"), fitPages}});
    json.insert(QStringLiteral("footnotes"), QJsonObject{{QStringLiteral("place"), idOf(footnoteNames, footnotes)}});
    json.insert(QStringLiteral("other"),
                QJsonObject{{QStringLiteral("frontMatter"), idOf(frontMatterNames, frontMatter)},
                            {QStringLiteral("taskBoxes"), taskBoxes ? QStringLiteral("show") : QStringLiteral("hide")}});
    json.insert(QStringLiteral("items"), items);
    return json;
}

std::optional<PrintSettings> PrintSettings::fromJson(const QJsonObject &json, QString *error)
{
    if (json.value(QStringLiteral("format")).toString() != QLatin1String(formatName)
        || json.value(QStringLiteral("items")).toArray().size() > mostItems) {
        if (error)
            *error = QObject::tr("It is not a Visual Notepad print settings file.");
        return std::nullopt;
    }
    PrintSettings s;
    const PrintSettings d;
    const QJsonObject pages = group(json, "pages");
    s.range = readText(pages, "range", d.range,
                       {QStringLiteral("all"), QStringLiteral("currentPage"), QStringLiteral("selection"),
                        QStringLiteral("custom")});
    s.customPages = readText(pages, "custom", d.customPages);
    s.paper = readText(pages, "paper", d.paper);
    s.orientation = readText(pages, "orientation", d.orientation, {QStringLiteral("portrait"), QStringLiteral("landscape")});
    s.margins = readText(pages, "margins", d.margins);
    const QJsonObject headerFooter = group(json, "headerFooter");
    s.header = readText(headerFooter, "header", d.header);
    s.footer = readText(headerFooter, "footer", d.footer);
    const QJsonObject text = group(json, "text");
    s.lineNumbers = readFlag(text, "lineNumbers", d.lineNumbers);
    s.wrap = readFlag(text, "wrap", d.wrap);
    s.fontSize = int(readNumber(text, "fontSize", d.fontSize, 4, 96));
    const QJsonObject markdown = group(json, "markdown");
    s.sourceText = readText(markdown, "print", QStringLiteral("visual")) == QLatin1String("source");
    s.columns = int(readNumber(markdown, "columns", d.columns, 1, 2));
    s.linkAddresses = read(markdown, "linkAddresses", linkNames, d.linkAddresses);
    s.justifyText = readFlag(markdown, "justifyText", d.justifyText);
    const QJsonObject figures = group(json, "figuresAndTables");
    s.numberFigures = readFlag(figures, "number", d.numberFigures);
    s.captions = read(figures, "captions", captionNames, d.captions);
    s.mentionMoved = readFlag(figures, "mentionMoved", d.mentionMoved);
    s.wrapNarrow = readFlag(figures, "wrapNarrow", d.wrapNarrow);
    s.picturesTogether = read(figures, "picturesTogether", togetherNames, d.picturesTogether);
    const QJsonObject sizes = group(json, "textSizes");
    const auto size = [&](const char *key, qreal fallback) {
        const qreal value = readNumber(sizes, key, fallback, 0, mostPoints);
        return value > 0 && value < leastPoints ? leastPoints : value;
    };
    s.sizes.body = size("body", 0);
    s.sizes.scale = readFlag(sizes, "scale", true);
    s.sizes.smallestTable = size("smallestTable", d.sizes.smallestTable);
    if (!s.sizes.scale) {
        s.sizes.heading1 = size("heading1", 0);
        s.sizes.heading2 = size("heading2", 0);
        s.sizes.heading3 = size("heading3", 0);
        s.sizes.heading4 = size("heading4to6", 0);
        s.sizes.code = size("code", 0);
        s.sizes.table = size("table", 0);
        s.sizes.footnote = size("footnotes", 0);
        s.sizes.headerFooter = size("headerFooter", 0);
    }
    const QJsonObject code = group(json, "code");
    s.codeLines = read(code, "longLines", codeLineNames, d.codeLines);
    s.codeLineNumbers = readFlag(code, "lineNumbers", d.codeLineNumbers);
    s.codeColors = readText(code, "colours", QStringLiteral("visual")) != QLatin1String("blackAndWhite");
    s.codeShading = readFlag(code, "shaded", d.codeShading);
    const QJsonObject equations = group(json, "equations");
    s.numberEquations = readFlag(equations, "number", d.numberEquations);
    s.wideEquations = read(equations, "tooWide", wideNames, d.wideEquations);
    const QJsonObject breaks = group(json, "pageBreaks");
    s.breakBeforeTopHeading = readFlag(breaks, "beforeTopHeading", d.breakBeforeTopHeading);
    s.breakAtRules = readFlag(breaks, "atRules", d.breakAtRules);
    s.avoidSingleLines = readFlag(breaks, "avoidSingleLines", d.avoidSingleLines);
    s.fitPages = readFlag(breaks, "fitPages", d.fitPages);
    s.footnotes = read(group(json, "footnotes"), "place", footnoteNames, d.footnotes);
    const QJsonObject other = group(json, "other");
    s.frontMatter = read(other, "frontMatter", frontMatterNames, d.frontMatter);
    s.taskBoxes = readText(other, "taskBoxes", QStringLiteral("show")) != QLatin1String("hide");
    s.items = json.value(QStringLiteral("items")).toArray();
    return s;
}

PrintSettings PrintSettings::lastUsed(bool markdown)
{
    const Settings &settings = Settings::instance();
    // The newer choices, as a settings file has them; the older ones have
    // keys of their own, which win.
    const QJsonObject more = QJsonDocument::fromJson(settings.text(key::printMore).toUtf8()).object();
    PrintSettings s = more.isEmpty() ? PrintSettings() : fromJson(more).value_or(PrintSettings());
    s.range = QStringLiteral("all"); // (The pages are chosen each time.)
    s.customPages.clear();
    s.paper = settings.text(key::printPaper);
    s.orientation = settings.text(key::printOrientation) == QLatin1String("landscape") ? QStringLiteral("landscape")
                                                                                       : QStringLiteral("portrait");
    s.margins = settings.text(key::printMargins);
    s.header = settings.text(markdown ? key::printMarkdownHeader : key::printHeader);
    s.footer = settings.text(key::printFooter);
    s.lineNumbers = settings.flag(key::printLineNumbers);
    s.wrap = settings.flag(key::printWrap);
    s.fontSize = settings.number(key::printFontSize) > 0 ? settings.number(key::printFontSize) : 10;
    s.sourceText = settings.text(key::printMarkdown) == QLatin1String("source");
    s.columns = qBound(1, settings.number(key::printColumns), 2);
    if (!settings.flag(key::printLinkAddresses))
        s.linkAddresses = LinkAddresses::None;
    else if (s.linkAddresses == LinkAddresses::None)
        s.linkAddresses = LinkAddresses::After;
    if (!more.contains(QStringLiteral("textSizes"))) {
        // Before the sizes were in points: a share of the Visual view's.
        const int percent = settings.number(key::printTextSize);
        if (percent > 0 && percent != 100)
            s.sizes.body = TextSizes::visualBody() * qBound(50, percent, 200) / 100.0;
    }
    return s;
}

PrintSettings PrintSettings::builtInDefaults(bool markdown)
{
    PrintSettings s;
    if (markdown)
        s.header = QStringLiteral("documentTitle"); // (headerId(Header::DocumentTitle))
    return s;
}

void PrintSettings::remember(bool markdown) const
{
    Settings &settings = Settings::instance();
    const Settings::ChangeBatch batch;
    settings.setValue(markdown ? key::printMarkdownHeader : key::printHeader, header);
    settings.setValue(key::printFooter, footer);
    settings.setValue(key::printLineNumbers, lineNumbers);
    settings.setValue(key::printWrap, wrap);
    settings.setValue(key::printFontSize, fontSize);
    settings.setValue(key::printMargins, margins);
    settings.setValue(key::printOrientation, orientation);
    settings.setValue(key::printPaper, paper);
    if (markdown) {
        settings.setValue(key::printMarkdown, sourceText ? QStringLiteral("source") : QStringLiteral("visual"));
        settings.setValue(key::printColumns, columns);
        settings.setValue(key::printLinkAddresses, linkAddresses != LinkAddresses::None);
        QJsonObject json = toJson();
        json.remove(QStringLiteral("items")); // (Those are a document's own.)
        settings.setValue(key::printMore, QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact)));
    }
}

QString settingsFilePath(const QString &documentPath, int version)
{
    const QFileInfo document(documentPath);
    return document.dir().filePath(document.fileName() + QStringLiteral(".v%1").arg(version)
                                   + QLatin1String(settingsSuffix));
}

QList<SettingsFile> settingsFiles(const QString &documentPath)
{
    QList<SettingsFile> files;
    if (documentPath.isEmpty())
        return files;
    const QFileInfo document(documentPath);
    const QRegularExpression name(QStringLiteral("^") + QRegularExpression::escape(document.fileName())
                                  + QStringLiteral("\\.v(\\d+)") + QRegularExpression::escape(QLatin1String(settingsSuffix))
                                  + u'$');
    const QDir dir = document.dir();
    // (The name as a pattern would read "[...]" in it as one: only the suffix is.)
    // (Hidden ones too: a hidden document's files are hidden.)
    const QStringList entries = dir.entryList({u'*' + QLatin1String(settingsSuffix)}, QDir::Files | QDir::Hidden);
    for (const QString &entry : entries) {
        const QRegularExpressionMatch match = name.match(entry);
        bool number = false;
        const int version = match.hasMatch() ? match.captured(1).toInt(&number) : 0;
        if (number) // (Not one past the largest int.)
            files.append({version, dir.filePath(entry)});
    }
    std::sort(files.begin(), files.end(), [](const SettingsFile &a, const SettingsFile &b) { return a.version > b.version; });
    return files;
}

namespace {

// The file's bytes, if readSettingsFile would take them: never a file it
// refuses as a whole (too large, or too many items), else why in *error.
std::optional<QByteArray> settingsBytes(const PrintSettings &settings, QString *error)
{
    QByteArray bytes;
    if (settings.items.size() <= PrintSettings::mostItems)
        bytes = QJsonDocument(settings.toJson()).toJson(QJsonDocument::Indented);
    if (bytes.isEmpty() || bytes.size() > mostSettingsFileBytes) {
        if (error)
            *error = QObject::tr("These settings are too large to save (over %1 MB, or over %2 figures and tables): "
                                 "shorten or remove some captions.")
                         .arg(mostSettingsFileBytes / (1024 * 1024))
                         .arg(PrintSettings::mostItems);
        return std::nullopt;
    }
    return bytes;
}

} // namespace

bool writeSettingsFile(const QString &path, const PrintSettings &settings, QString *error)
{
    const std::optional<QByteArray> bytes = settingsBytes(settings, error);
    if (!bytes)
        return false;
    // Never through a link: the file it leads to may be another's.
    ReplacingFile file(path);
    if (!file.open(error))
        return false;
    file.device()->write(*bytes);
    return file.commit(error);
}

std::optional<PrintSettings> readSettingsFile(const QString &path, QString *error, int *schemaVersion)
{
    const auto notSettings = [error] {
        if (error)
            *error = QObject::tr("It is not a Visual Notepad print settings file.");
        return std::nullopt;
    };
    // Only a file (through a link or not), and read only if small enough:
    // a FIFO beside the document would block the window until something
    // wrote to it, and a huge file would take the memory it holds.
    QFile file(path);
#ifdef Q_OS_UNIX
    // Opened without waiting for a writer (no effect on a file), then looked at.
    const int handle = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (handle < 0) {
        if (error)
            *error = QString::fromLocal8Bit(strerror(errno));
        return std::nullopt;
    }
    struct stat status;
    if (::fstat(handle, &status) != 0 || !S_ISREG(status.st_mode)) {
        ::close(handle);
        return notSettings();
    }
    if (!file.open(handle, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(handle);
#else
    // (No FIFOs in folders here; a pipe or a device by name is not a file.)
    if (const QFileInfo info(path); info.exists() && !info.isFile())
        return notSettings();
    if (!file.open(QIODevice::ReadOnly)) {
#endif
        if (error)
            *error = file.errorString();
        return std::nullopt;
    }
    if (file.size() > mostSettingsFileBytes)
        return notSettings();
    const QByteArray data = file.read(mostSettingsFileBytes + 1);
    if (data.size() > mostSettingsFileBytes)
        return notSettings();
    QJsonParseError parse;
    const QJsonDocument json = QJsonDocument::fromJson(data, &parse);
    if (parse.error != QJsonParseError::NoError || !json.isObject())
        return notSettings();
    if (schemaVersion)
        *schemaVersion = json.object().value(QStringLiteral("version")).toInt(0);
    return PrintSettings::fromJson(json.object(), error);
}

} // namespace vn::print
