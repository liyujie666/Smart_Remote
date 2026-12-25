#pragma once
#include <QByteArray>
#include <QSize>
#include <memory>

namespace codec {
// Synchronous Windows software MFT. Creation, use and destruction all belong
// to the media worker. An empty packet tells VideoEncoder to fall back.
class MfCpuEncoder final {
public:
    MfCpuEncoder();
    ~MfCpuEncoder();
    bool open(QSize size, int fps, int kbps);
    QByteArray encode(const uchar *y, int yStride, const uchar *uv, int uvStride);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
