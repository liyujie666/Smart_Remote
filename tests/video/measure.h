#pragma once
#include <QImage>
#include <cmath>

inline bool idr(QByteArrayView packet)
{
    for (qsizetype i = 0; i + 3 < packet.size(); ++i) {
        if (packet[i] || packet[i + 1] || packet[i + 2] != 1) continue;
        const auto type = packet[i + 3] & 31;
        if (type == 1 || type == 5) return type == 5;
    }
    return false;
}

inline double textError(const QImage &original, QImage decoded)
{
    if (decoded.size() != original.size())
        decoded = decoded.scaled(original.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    decoded = decoded.convertToFormat(QImage::Format_RGB32);
    const auto y8 = [](QRgb c) { return (77*qRed(c) + 150*qGreen(c) + 29*qBlue(c) + 128) >> 8; };
    int count = 0, total = 0;
    for (int y = 0; y < original.height(); ++y) {
        auto a = reinterpret_cast<const QRgb *>(original.constScanLine(y));
        auto b = reinterpret_cast<const QRgb *>(decoded.constScanLine(y));
        for (int x = 0; x < original.width(); ++x) {
            if (y8(a[x]) <= 75) continue;
            ++count;
            total += std::abs(y8(b[x]) - y8(a[x]));
        }
    }
    return double(total) / count;
}
