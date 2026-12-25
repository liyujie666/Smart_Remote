#pragma once

#include <QImage>

namespace codec {
constexpr int MaxHeight = 1440;
constexpr int MaxWidth = 2560;
QSize frameSize(QSize source, int height);
QByteArray encode(const QImage &frame, int height = 1080, int quality = 78);
QImage decode(const QByteArray &jpeg);
}
