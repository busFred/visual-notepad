#include "markdown/FigureIndex.h"

#include "markdown/Folding.h"
#include "markdown/MarkdownEditing.h"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <utility>

namespace vn {

namespace figures {

namespace {

QString hashOf(const QString &text)
{
    // (Kept: Qt may load its cryptography anew for each one made.)
    thread_local QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.reset();
    hash.addData(text.toUtf8());
    return QString::fromLatin1(hash.result().toHex().left(24));
}

// A longer address is known by its hash: it would only fill the file.
constexpr qsizetype mostAddressLength = 400;

// Whether the address says nothing of this computer: a path from the
// document's folder, or a web address without a user's name or password.
bool isPublic(const QString &address)
{
    if (address.size() > mostAddressLength || md::mayNameOtherMachine(address))
        return false;
    QString plain = address;
    for (int round = 0; round < 3; ++round) { // (Escaped once more: "%252Fhome".)
        const QString trimmed = plain.trimmed();
        if (trimmed.startsWith(u'/') || trimmed.startsWith(u'\\') || trimmed.startsWith(u'~'))
            return false;
        static const QRegularExpression scheme(QStringLiteral("^([A-Za-z][A-Za-z0-9+.-]*):"));
        if (const QRegularExpressionMatch match = scheme.match(trimmed); match.hasMatch()) {
            // (A drive, "C:", is one too.)
            const QString name = match.captured(1).toLower();
            if (name != QLatin1String("http") && name != QLatin1String("https"))
                return false;
            if (!QUrl(trimmed).userInfo().isEmpty())
                return false;
        }
        plain = QUrl::fromPercentEncoding(plain.toUtf8());
    }
    return true;
}

bool isSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c;
}

struct ImageTag
{
    std::string_view source; // Raw, each of them: as in the HTML.
    std::string_view alt;
    std::string_view title;
};

// The attributes of the tag that start at `at`; sets `at` to its end.
ImageTag readImageTag(std::string_view html, size_t &at)
{
    ImageTag tag;
    const auto is = [](std::string_view name, std::string_view wanted) {
        return name.size() == wanted.size()
               && std::equal(name.begin(), name.end(), wanted.begin(), [](char a, char b) { return lower(a) == b; });
    };
    while (at < html.size() && html[at] != '>') {
        if (isSpace(html[at]) || html[at] == '/') {
            ++at;
            continue;
        }
        const size_t nameAt = at;
        while (at < html.size() && !isSpace(html[at]) && html[at] != '=' && html[at] != '>' && html[at] != '/')
            ++at;
        const std::string_view name = html.substr(nameAt, at - nameAt);
        while (at < html.size() && isSpace(html[at]))
            ++at;
        if (at >= html.size() || html[at] != '=') {
            if (name.empty()) // (A stray character: never the same place twice.)
                ++at;
            continue;
        }
        ++at;
        while (at < html.size() && isSpace(html[at]))
            ++at;
        std::string_view value;
        if (at < html.size() && (html[at] == '"' || html[at] == '\'')) {
            const size_t end = html.find(html[at], at + 1);
            value = html.substr(at + 1, end == std::string_view::npos ? end : end - at - 1);
            at = end == std::string_view::npos ? html.size() : end + 1;
        } else {
            const size_t valueAt = at;
            while (at < html.size() && !isSpace(html[at]) && html[at] != '>')
                ++at;
            value = html.substr(valueAt, at - valueAt);
        }
        // (The first of a name counts, an empty one too.)
        std::string_view *to = is(name, "src") ? &tag.source : is(name, "alt") ? &tag.alt : is(name, "title") ? &tag.title : nullptr;
        if (to && !to->data())
            *to = value;
    }
    return tag;
}

// A picture carried in the text: it can be megabytes, and is not read whole.
bool isData(std::string_view source)
{
    return source.size() > 5 && lower(source[0]) == 'd' && lower(source[1]) == 'a' && lower(source[2]) == 't'
           && lower(source[3]) == 'a' && source[4] == ':';
}

// The id of a picture by its "src", as in the HTML.
QString idOf(std::string_view source)
{
    if (!isData(source))
        return pictureId(attributeText(source));
    constexpr size_t part = 4096;
    QString some = QString::number(source.size()) + QLatin1Char('|')
                   + QString::fromLatin1(source.data(), qsizetype(std::min(part, source.size())));
    if (source.size() > part)
        some += QString::fromLatin1(source.data() + source.size() - part, qsizetype(part));
    return QStringLiteral("p#") + hashOf(some);
}

// The pictures of a block of nothing but pictures, in the wrappers
// folding::classify() takes for a figure's; none for any other block. Most
// blocks are told by their first letter.
QList<GroupPicture> onlyPictures(const core::Block &block, int index)
{
    if (block.kind != core::BlockKind::Html)
        return {};
    const std::string_view html(block.html.data(), block.html.size());
    QList<GroupPicture> found;
    bool first = true;
    for (size_t at = 0; at < html.size();) {
        if (isSpace(html[at])) {
            ++at;
            continue;
        }
        if (html[at] != '<')
            return {};
        const size_t start = at++;
        const bool closing = at < html.size() && html[at] == '/';
        if (closing)
            ++at;
        char name[8] = {};
        size_t length = 0;
        while (at < html.size() && ((lower(html[at]) >= 'a' && lower(html[at]) <= 'z') || (html[at] >= '0' && html[at] <= '9'))) {
            if (length + 1 >= sizeof name)
                return {};
            name[length++] = lower(html[at++]);
        }
        const std::string_view tag(name, length);
        if (std::exchange(first, false) && (closing || tag == "br" || tag == "span"))
            return {}; // (No figure's first tag there.)
        if (tag == "img") {
            const ImageTag image = readImageTag(html, at);
            if (image.source.starts_with("vn-math"))
                return {};
            const std::string_view text = image.alt.empty() ? image.title : image.alt;
            found.append({index, int(start), int(qMin(at + 1, html.size()) - start), idOf(image.source),
                          attributeText(text).simplified()});
        } else if (tag == "p" || tag == "div" || tag == "center" || tag == "a" || tag == "br" || tag == "span") {
            readImageTag(html, at); // (Past its attributes, quoted ones too.)
        } else {
            return {};
        }
        if (at >= html.size())
            return {}; // (A tag without an end.)
        ++at;
    }
    return found;
}

} // namespace

// The value of an attribute, its character references read as Qt's HTML
// reader does (those a renderer writes, and any by number).
QString attributeText(std::string_view raw)
{
    const QString text = QString::fromUtf8(raw.data(), qsizetype(raw.size()));
    if (!text.contains(u'&'))
        return text;
    static const QRegularExpression reference(QStringLiteral("&(?:#(\\d{1,7})|#[xX]([0-9a-fA-F]{1,6})|(amp|lt|gt|quot|apos|nbsp));"));
    QString out;
    qsizetype at = 0;
    for (auto it = reference.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        out += QStringView(text).mid(at, m.capturedStart() - at);
        at = m.capturedEnd();
        const QString name = m.captured(3);
        const char32_t code = !m.captured(1).isEmpty()   ? m.captured(1).toUInt()
                              : !m.captured(2).isEmpty() ? m.captured(2).toUInt(nullptr, 16)
                              : name == u"amp"           ? U'&'
                              : name == u"lt"            ? U'<'
                              : name == u"gt"            ? U'>'
                              : name == u"quot"          ? U'"'
                              : name == u"apos"          ? U'\''
                                                         : U'\u00a0';
        out += QChar::fromUcs4(code);
    }
    out += QStringView(text).mid(at);
    return out;
}

QString pictureId(const QString &address)
{
    return isPublic(address) ? QStringLiteral("p:") + address : QStringLiteral("p#") + hashOf(address);
}

QString diagramId(const QString &code)
{
    return QStringLiteral("d:") + hashOf(code);
}

QString documentDiagramId()
{
    return QStringLiteral("d:document");
}

QList<Found> findInHtml(std::string_view html, bool carried)
{
    QList<Found> found;
    for (size_t at = html.find('<'); at != std::string_view::npos && at + 4 < html.size(); at = html.find('<', at)) {
        if (html.compare(at, 4, "<!--") == 0) {
            const size_t end = html.find("-->", at + 4);
            if (end == std::string_view::npos)
                break;
            at = end + 3;
            continue;
        }
        if (lower(html[at + 1]) != 'i' || lower(html[at + 2]) != 'm' || lower(html[at + 3]) != 'g'
            || !(isSpace(html[at + 4]) || html[at + 4] == '/')) {
            ++at;
            continue;
        }
        const int offset = int(at);
        at += 4;
        const std::string_view source = readImageTag(html, at).source;
        if (!source.empty() && !source.starts_with("vn-") && (carried || !isData(source)))
            found.append({idOf(source), offset});
    }
    return found;
}

QList<Found> find(const core::Block &block)
{
    if (block.kind == core::BlockKind::Html)
        return findInHtml({block.html.data(), block.html.size()});
    if (folding::diagramLanguage(block) != folding::DiagramLanguage::None)
        return {{diagramId(QString::fromUtf8(block.text.data(), qsizetype(block.text.size()))), 0}};
    return {};
}

QList<PictureGroup> pictureGroups(std::span<const core::Block> blocks)
{
    QList<PictureGroup> groups;
    PictureGroup run;
    const auto finish = [&] {
        if (run.pictures.size() > 1)
            groups.append(std::move(run));
        run = {};
    };
    for (size_t i = 0; i < blocks.size(); ++i) {
        // (All of a long document at each key press: most say themselves that
        // there is none, without a look at their HTML.)
        const QList<GroupPicture> pictures = blocks[i].has_picture ? onlyPictures(blocks[i], int(i)) : QList<GroupPicture>();
        if (pictures.isEmpty() || (!run.pictures.isEmpty() && run.pictures.size() + pictures.size() > mostTogether))
            finish();
        if (pictures.isEmpty())
            continue;
        if (run.pictures.isEmpty())
            run.firstBlock = int(i);
        run.lastBlock = int(i);
        run.pictures += pictures;
    }
    finish();
    return groups;
}

} // namespace figures

QString togetherName(PicturesTogether together)
{
    switch (together) {
    case PicturesTogether::OneLarge:
        return QStringLiteral("large");
    case PicturesTogether::EqualTiles:
        return QStringLiteral("tiles");
    case PicturesTogether::OneBelowTheOther:
        return QStringLiteral("below");
    case PicturesTogether::SideBySide:
        break;
    }
    return QStringLiteral("side");
}

std::optional<PicturesTogether> togetherFrom(const QString &name)
{
    for (const PicturesTogether together : {PicturesTogether::SideBySide, PicturesTogether::OneLarge,
                                            PicturesTogether::EqualTiles, PicturesTogether::OneBelowTheOther}) {
        if (togetherName(together) == name)
            return together;
    }
    return std::nullopt;
}

FigureIndex::FigureIndex(std::span<const core::Block> blocks)
{
    for (size_t i = 0; i < blocks.size(); ++i) {
        const core::Block &block = blocks[i];
        // (Those carried in the text too: a group is known by its first.)
        const QList<figures::Found> found = block.kind == core::BlockKind::Html
                                                ? figures::findInHtml({block.html.data(), block.html.size()}, true)
                                                : figures::find(block);
        for (const figures::Found &figure : found)
            m_places[figure.id].append({int(i), figure.offset});
    }
}

int FigureIndex::before(const QString &id, Place place) const
{
    const auto it = m_places.constFind(id);
    return it == m_places.cend() ? 0 : int(std::lower_bound(it->cbegin(), it->cend(), place) - it->cbegin());
}

FigureScales FigureIndex::scalesAt(const FigureScales &scales, const QList<figures::Found> &found, Place place) const
{
    FigureScales here;
    QHash<QString, int> counts;
    for (const figures::Found &figure : found) {
        const auto sized = scales.constFind(figure.id);
        if (sized == scales.cend())
            continue;
        const int nth = ++counts[figure.id];
        if (const auto scale = sized->constFind(before(figure.id, place) + nth); scale != sized->cend())
            here[figure.id].insert(nth, *scale);
    }
    return here;
}

} // namespace vn
