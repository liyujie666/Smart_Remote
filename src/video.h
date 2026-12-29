#pragma once

#include <QImage>
#include <memory>

struct AVFrame;

namespace codec {
class GpuSurface;

// An asynchronous Qt hand-off. A picture alone defers conversion while
// hidden. With a GPU surface it also provides same-frame fallback.
struct DisplayFrame {
    QImage image;
    std::shared_ptr<GpuSurface> surface;
    std::shared_ptr<AVFrame> picture;
    bool isNull() const { return !surface && !picture && image.isNull(); }
    QSize size() const;
    QImage toImage() const;
};

struct VideoSettings {
    int height = 1080; // Short side of a 16:9 bounding box; never upscale.
    int fps = 60;
    int bitrateKbps = 12000;
    bool hardware = true;
    bool jpegOnly = false;
    QSize displayLimit{}; // Viewer screen in physical pixels. Empty follows the host.
    bool textProfile = false; // Retain 1080p at the normal 720p transition.
    bool adaptive = false; // Reserve headroom before the first bandwidth estimate.
    bool hevc = false; // Negotiated, hardware only. Failure returns an empty packet.
    bool operator==(const VideoSettings &) const = default;
};

// Stateful, single-worker use. A nonempty packet is exactly one Annex B
// H.264/HEVC access unit or one JPEG. Apply backpressure *before* encoding, since
// subsequent access units may reference any packet sent since the last IDR.
class VideoEncoder final {
public:
    struct Counters {
        quint64 starts = 0;
        quint64 retunes = 0;
        quint64 rejectedRetunes = 0;
    };
    VideoEncoder();
    ~VideoEncoder();
    QByteArray encode(const QImage &frame, VideoSettings settings = {});
    // Only after a fresh capture reports unchanged pixels. The result is a
    // new reference picture and, if nonempty, must be delivered in order.
    QByteArray refine(const VideoSettings &settings);
    bool textDesktop() const;
    QString backend() const;
    Counters counters() const { return m_counts; }
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
    Counters m_counts;
    const bool m_liveRate;
    const bool m_limitBursts;
    bool m_refineFailed = false;
};

class VideoDecoder final {
public:
    enum class Presentation { Immediate, DeferSoftware };
    VideoDecoder();
    ~VideoDecoder();
    // Probe the FFmpeg decoder and the default D3D11 device. The first
    // picture still has to decode successfully at the negotiated size.
    static bool supportsHevc();
    QImage decode(const QByteArray &packet, bool hardware = true);
    DisplayFrame decodeForDisplay(const QByteArray &packet, bool gpu, bool hardware = true);
    // False means decode failure. True with an empty result means a validated
    // predicted picture matching skipSize advanced the reference chain only.
    // An empty skipSize always requests a displayable frame.
    bool decodeQueued(const QByteArray &packet, bool gpu, bool hardware, QSize skipSize,
                      DisplayFrame &out, bool hevc = false,
                      Presentation presentation = Presentation::Immediate);
    QString backend() const;
    void reset();
private:
    friend struct DisplayFrame;
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
