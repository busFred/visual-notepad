#pragma once

#include <QImageReader>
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
    if (bytes.startsWith(QByteArrayView("\0\0\1\0", 4)))
        return "ico";
    if (bytes.startsWith(QByteArrayView("\0\0\2\0", 4)))
        return "cur";
    return {};
}

inline void selectFormat(QImageReader &reader, const QByteArray &format)
{
    reader.setFormat(format);
    reader.setDecideFormatFromContent(false);
    reader.setAutoDetectImageFormat(false); // No fallback to a different handler on malformed input.
}

} // namespace vn
