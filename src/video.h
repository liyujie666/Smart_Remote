#pragma once

#include <QImage>
#include <memory>

namespace codec {
struct VideoSettings {
    int height = 1080; // Short side of a 16:9 bounding box; never upscale.
    int fps = 60;
    int bitrateKbps = 12000;
    bool hardware = true;
    bool jpegOnly = false;
    QSize displayLimit{}; // Viewer screen in physical pixels. Empty follows the host.
    bool operator==(const VideoSettings &) const = default;
};

// Stateful, single-worker use. A nonempty packet is exactly one Annex B
// H.264 access unit or one JPEG. Apply backpressure *before* encoding, since
// subsequent access units may reference any packet sent since the last IDR.
class VideoEncoder final {
public:
    VideoEncoder();
    ~VideoEncoder();
    QByteArray encode(const QImage &frame, VideoSettings settings = {});
    QString backend() const;
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

class VideoDecoder final {
public:
    VideoDecoder();
    ~VideoDecoder();
    QImage decode(const QByteArray &packet, bool hardware = true);
    QString backend() const;
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
