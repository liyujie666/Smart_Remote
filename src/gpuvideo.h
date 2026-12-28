#pragma once

#include <QSize>
#include <memory>

struct AVFrame;
struct ID3D11Texture2D;

namespace codec {
// Producer and consumer use different D3D11 devices. Never give Qt the
// decoder's reference texture or access Qt's immediate context on the worker.
class GpuSurface {
public:
    enum class Result { Copied, Busy, Failed };
    virtual ~GpuSurface() = default;
    virtual QSize size() const = 0;
    virtual Result copyTo(ID3D11Texture2D *target) = 0;
};

class GpuConverter {
public:
    static constexpr int Capacity = 3;
    GpuConverter();
    ~GpuConverter();
    void reset();
    std::shared_ptr<GpuSurface> convert(const AVFrame *frame);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
