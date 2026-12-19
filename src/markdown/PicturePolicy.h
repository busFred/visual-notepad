#pragma once

#include <QImageReader>
#include <QtEndian>
#include <functional>

namespace vn {

// Passed with each render, never taken from another document sharing a cache.
struct PicturePolicy
{
    bool allowRare = false;
    std::function<void()> blocked;

    bool permitsRare() const
    {
        if (!allowRare && blocked)
            blocked();
        return allowRare;
    }
};

// ICONDIR and its first 16-byte directory entry are the longest header checked.
inline constexpr int pictureHeaderBytes = 22;

inline QByteArray rasterFormat(QByteArrayView bytes)
{
    if (bytes.startsWith("\x89PNG\r\n\x1a\n"))
        return "png";
    if (bytes.startsWith("\xff\xd8\xff"))
        return "jpeg";
    if (bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a"))
        return "gif";
    if (bytes.startsWith("RIFF") && bytes.size() >= 12 && bytes.sliced(8, 4) == "WEBP")
        return "webp";
    if (bytes.startsWith("BM"))
        return "bmp";
    // TGA can start with the same four bytes as a cursor. Require an
    // actual directory and a nonempty first image after all the entries.
    if (bytes.size() >= pictureHeaderBytes && bytes[0] == 0 && bytes[1] == 0 && bytes[3] == 0
        && (bytes[2] == 1 || bytes[2] == 2) && bytes[9] == 0) {
        const auto count = qFromLittleEndian<quint16>(bytes.data() + 4);
        const auto size = qFromLittleEndian<quint32>(bytes.data() + 14);
        const auto offset = qFromLittleEndian<quint32>(bytes.data() + 18);
        if (count && size && offset >= 6u + 16u * count)
            return bytes[2] == 1 ? "ico" : "cur";
    }
    return {};
}

inline void selectFormat(QImageReader &reader, const QByteArray &format)
{
    reader.setFormat(format);
    reader.setDecideFormatFromContent(false);
    reader.setAutoDetectImageFormat(false); // No fallback to a different handler on malformed input.
}

} // namespace vn
