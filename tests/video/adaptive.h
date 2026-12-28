#pragma once
#include "measure.h"
#include "video.h"
#include <QElapsedTimer>
#include <QTest>
#include <array>

// Preserve the source position for every received access unit. A single
// capture worker submits frames in order, with no idle or dropped pictures.
struct AdaptiveTrial {
    static constexpr int seconds = 55;
    static int capacity(int ms)
    {
        if (ms < 3000 || ms >= 37000) return 16000;
        if (ms < 25000) return 4000;
        return ((ms - 25000) / 2000) % 2 ? 4800 : 3200;
    }
    static int weakCapacity(int ms)
    {
        const int kbps = capacity(ms);
        return kbps == 16000 ? kbps : kbps / 2;
    }
    const bool weak = qEnvironmentVariableIntValue("SR_ADAPTIVE_WEAK") == 1;
    struct Sample { int at; QByteArray packet; };
    QList<Sample> samples;
    struct Interval {
        int target = 0, height = 0, fps = 0, changes = 0;
        int received = 0, bytes = 0, peak = 0, slow = 0, idrs = 0;
        QList<int> gaps;
        int last = 0, measured = 0;
        double error = 0;
    };
    std::array<Interval, seconds> periods{};
    std::array<std::atomic<int>, seconds * 90> tops{};
    int captured = 0;
    const QImage &doc;
    int offset;
    AdaptiveTrial(const QImage &source, int start) : doc(source), offset(start) {}

    QImage grab(int ms)
    {
        const int top = offset + (12000 - std::abs(ms % 24000 - 12000)) * 270 / 1000;
        if (captured < int(tops.size())) tops[captured++] = top;
        return doc.copy(0, top, 1920, 1080);
    }

    void report(const QList<qint64> &forwarded)
    {
        // Decode again after the timed test. Sample the first frame received
        // in each 100 ms interval without delaying network feedback.
        codec::VideoDecoder decoder;
        int last = -1, index = 0, next = 0;
        for (const auto &s : samples) {
            QVERIFY(index < int(tops.size()));
            const auto image = decoder.decode(s.packet, false);
            QVERIFY(!image.isNull());
            auto &p = periods[s.at / 1000];
            ++p.received;
            p.bytes += int(s.packet.size());
            p.peak = std::max(p.peak, int(s.packet.size()));
            p.idrs += idr(s.packet);
            if (last >= 0) {
                p.gaps.append(s.at - last);
                p.slow += s.at - last > 250;
            }
            last = p.last = s.at;
            if (s.at >= next) {
                p.error += textError(doc.copy(0, tops[index], 1920, 1080), image);
                ++p.measured;
                next = (s.at / 100 + 1) * 100;
            }
            ++index;
        }
        last = 0;
        for (int i = 0; i < seconds; ++i) {
            auto &p = periods[i];
            if (p.received) last = p.last;
            std::sort(p.gaps.begin(), p.gaps.end());
            qInfo() << "adaptive" << offset << i << (weak ? weakCapacity(i * 1000) : capacity(i * 1000))
                    << p.target << p.height << p.fps << p.changes
                    << p.received << p.bytes << p.peak << p.idrs << p.slow
                    << (p.gaps.isEmpty() ? -1 : p.gaps[p.gaps.size() * 95 / 100])
                    << (p.gaps.isEmpty() ? -1 : p.gaps.last()) << (i + 1) * 1000 - last
                    << (p.measured ? p.error / p.measured : -1) << forwarded.value(i);
        }
        QVERIFY(last > (seconds - 1) * 1000);
    }
};
