#include "codec.h"
#include "protocol.h"
#include <QBuffer>
#include <QImageReader>
#include <algorithm>

namespace codec {
QSize frameSize(QSize source, int height, QSize displayLimit)
{
    if (source.isEmpty()) return {};
    height = std::clamp(height, 360, MaxHeight);
    QSize limit(height * MaxWidth / MaxHeight, height);
    if (source.width() < source.height()) limit.transpose();
    // Only the host's quality limit rotates with the source. The viewer's
    // physical screen can have a different orientation and aspect ratio.
    if (!displayLimit.isEmpty()) limit = limit.boundedTo(displayLimit);
    if (source.boundedTo(limit) == source) return source;
    return source.scaled(limit, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
}

QByteArray encode(const QImage &frame, int height, int quality, QSize displayLimit)
{
    if (frame.isNull()) return {};
    const QSize size = frameSize(frame.size(), height, displayLimit);
    const QImage source = size == frame.size() ? frame : frame.scaled(size);
    QByteArray bytes;
    QBuffer out(&bytes);
    if (!out.open(QIODevice::WriteOnly) || !source.save(&out, "JPEG", std::clamp(quality, 1, 95))
        || bytes.size() > wire::MaxJpeg)
        return {};
    return bytes;
}

QImage decode(const QByteArray &jpeg)
{
    if (jpeg.isEmpty() || jpeg.size() > wire::MaxJpeg)
        return {};
    QBuffer in;
    in.setData(jpeg);
    in.open(QIODevice::ReadOnly);
    QImageReader reader(&in, "jpeg");
    reader.setAutoDetectImageFormat(false);
    const QSize size = reader.size();
    if (size.isEmpty() || size != frameSize(size, MaxHeight))
        return {};
    return reader.read();
}
}
