// Offscreen codec and ordered-link replay. No desktop capture, socket or input.
#include "document.h"
#include "measure.h"
#include "video.h"
#include <QElapsedTimer>
#include <QGuiApplication>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace {
struct Run {
    const QImage &doc;
    bool hardware;
    codec::VideoEncoder encoder;
    codec::VideoDecoder decoder;
    double elapsed = 0;

    Run(const QImage &source, bool hw) : doc(source), hardware(hw) {}

    // The baseline predates these counters. Report missing values as -1.
    template<typename Encoder>
    static std::array<int, 3> counters(const Encoder &e)
    {
        if constexpr (requires { e.counters(); }) {
            const auto c = e.counters();
            return {int(c.starts), int(c.retunes), int(c.rejectedRetunes)};
        }
        return {-1, -1, -1};
    }

    bool segment(const char *name, int offset, int h, int fps, int kbps, int frames, int linkKbps)
    {
        double ready = 0, maxGap = 0, firstMs = 0, totalError = 0, totalMs = 0;
        int gaps = 0, gaps150 = 0, gaps500 = 0, keys = 0, first = 0, peak = 0, samples = 0, firstKey = 0;
        double firstError = 0;
        const auto start = counters(encoder);
        qint64 bytes = 0, tail = 0;
        const int tailFrames = std::min(frames, 2 * fps);
        for (int i = 0; i < frames; ++i) {
            // Scroll 270 px/s. Compare identical source pixels between binaries.
            const int top = offset + int(std::lround(270 * (elapsed + double(i + 1) / fps)));
            auto source = doc.copy(0, top, 1920, 1080);
            QElapsedTimer clock;
            clock.start();
            const auto packet = encoder.encode(source, {h, fps, kbps, hardware});
            const double ms = clock.nsecsElapsed() / 1e6;
            if (packet.isEmpty() || packet.startsWith("\xff\xd8")) return false;
            auto decoded = decoder.decode(packet, hardware);
            if (decoded.size() != QSize(h * 16 / 9, h)) return false;
            const bool key = idr(packet);
            if (!i) {
                firstError = textError(source, decoded);
                first = int(packet.size());
                firstMs = ms;
                firstKey = int(key);
            } else {
                peak = std::max(peak, int(packet.size()));
                keys += int(key);
                totalMs += ms;
            }
            if ((i + 1) % (fps / 15) == 0) {
                totalError += textError(source, decoded);
                ++samples;
            }
            bytes += packet.size();
            if (i >= frames - tailFrames) tail += packet.size();
            // The simulated link starts empty for each segment. The first
            // frame's serialization is deliberately separate from the gaps.
            const double done = std::max(ready, 1000.0 * i / fps) + 8.0 * packet.size() / linkKbps;
            if (i) {
                maxGap = std::max(maxGap, done - ready);
                gaps150 += done - ready > 150;
                gaps += done - ready > 250;
                gaps500 += done - ready > 500;
            }
            ready = done;
        }
        elapsed += double(frames) / fps;
        auto delta = counters(encoder);
        for (int i = 0; i < 3; ++i) if (delta[i] >= 0) delta[i] -= start[i];
        std::printf("%s,%d,%s,%d,%d,%d,%d,%.3f,%d,%d,%.3f,%d,%d,%.1f,%.1f,%.3f,%d,%.2f,%d,%d,%d,%.3f,%d,%d,%d\n",
                    name, offset, encoder.backend().toUtf8().constData(), h, fps, kbps, frames,
                    firstMs, first, firstKey, totalMs / (frames - 1), peak, keys,
                    0.008 * bytes * fps / frames, 0.008 * tail * fps / tailFrames,
                    totalError / samples, linkKbps, maxGap, gaps, gaps150, gaps500, firstError,
                    delta[0], delta[1], delta[2]);
        std::fflush(stdout);
        return true;
    }
};
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QImage doc = scrollingDocument();
    if (doc.isNull()) return 1;
    std::puts("stage,offset,backend,height,fps,target_kbps,frames,first_ms,first_bytes,first_idr,"
              "rest_mean_ms,rest_peak_bytes,rest_idrs,avg_kbps,tail_kbps,text_mae,link_kbps,max_gap_ms,gaps_over_250,"
              "gaps_over_150,gaps_over_500,first_text_mae,starts,retunes,rejected");
    for (int offset : {0, 23, 46}) {
        for (bool hw : {true, false}) {
            Run run(doc, hw);
            if (!run.segment("initial", offset, 1080, 60, 12000, 18, 15000) ||
                !run.segment("cut9", offset, 1080, 60, 9000, 120, 10000) ||
                !run.segment("cut3.6", offset, 1080, 45, 3600, 315, 4000) ||
                !run.segment("restore", offset, 1080, 60, 12000, 180, 15000)) return 2;
        }
        // Observe multiple periodic keyframes separately from the initial IDR.
        if (!Run(doc, true).segment("steady", offset, 1080, 45, 3600, 585, 4000) ||
            !Run(doc, true).segment("steady", offset, 720, 30, 1800, 390, 2000)) return 3;
    }
}
