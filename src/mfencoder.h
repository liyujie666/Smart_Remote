#pragma once
#include <QByteArray>
#include <QSize>
#include <functional>
#include <memory>

namespace codec {
// HRD bytes. Some drivers keep the initial buffer across bitrate cuts.
// Limit it even at startup, allowing room for at least two average frames.
int hrdBytes(int kbps, int fps, int durationMs = 320, int ceiling = 150000);

// Single-frame Windows MFT adapter. Creation, use and destruction all belong
// to the media worker. An empty packet tells VideoEncoder to fall back.
class MfEncoder final {
public:
    MfEncoder();
    ~MfEncoder();
    // Zero selects the legacy buffer at startup and leaves it alone on retune.
    bool open(QSize size, int fps, int kbps, bool hardware, int bufferBytes, bool hevc = false);
    // A driver can accept a write and still fail the verification read.
    // Only Rejected guarantees that no rate change was accepted.
    enum class RateChange { Rejected, Unverified, Applied };
    RateChange setRate(int kbps, int fps, int bufferBytes);
    bool supportsRefinement() const;
    // The writer borrows tightly packed NV12 only for this call. On success
    // encodeDirect() submits that immutable picture, including for refinement.
    // On failure no input was submitted and the caller can use encode().
    bool writeDirect(const std::function<bool(uchar *, int)> &writer);
    QByteArray encodeDirect();
    QByteArray encode(const uchar *y, int yStride, const uchar *uv, int uvStride);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
