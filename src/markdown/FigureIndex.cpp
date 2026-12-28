#include "markdown/FigureIndex.h"

#include "markdown/Folding.h"
#include "markdown/MarkdownEditing.h"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>

namespace vn {

namespace figures {

namespace {

QString hashOf(const QString &text)
{
    return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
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

// The "src" of the tag whose attributes start at `at`; sets `at` past it.
QString sourceOfTag(std::string_view html, size_t &at)
{
    QString source;
    bool found = false;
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
        if (!found && name.size() == 3 && lower(name[0]) == 's' && lower(name[1]) == 'r' && lower(name[2]) == 'c') {
            // (One carried in the text can be megabytes, and is not looked at.)
            source = value.size() > 5 && lower(value[0]) == 'd' && lower(value[1]) == 'a' && lower(value[2]) == 't'
                             && lower(value[3]) == 'a' && value[4] == ':'
                         ? QString()
                         : attributeText(value);
            found = true;
        }
    }
    return source;
}

} // namespace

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

QList<Found> findInHtml(std::string_view html)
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
        const QString source = sourceOfTag(html, at);
        if (!source.isEmpty() && !source.startsWith(QLatin1String("vn-")))
            found.append({pictureId(source), offset});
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

} // namespace figures

FigureIndex::FigureIndex(std::span<const core::Block> blocks)
{
    for (size_t i = 0; i < blocks.size(); ++i) {
        for (const figures::Found &figure : figures::find(blocks[i]))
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
