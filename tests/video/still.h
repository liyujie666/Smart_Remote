#pragma once
#include "measure.h"
#include "video.h"
#include <QDir>
#include <QPainter>
#include <QTest>

// Each pair is a stationary page followed by movement. The last pause
// deliberately ends while refinement may still be in progress.
struct StillTrial {
    const QImage &document;
    int offset;
    static constexpr int boundaries[] = {0, 2600, 3450, 5850, 6700, 7440, 8340};
    struct Sample { qint64 ms; QByteArray packet; };
    QList<Sample> samples;
    int lastPhase = -1;

    QImage page(int phase, int delta = 0) const
    {
        int top = offset + phase / 2 * 230 + delta * 270 / 1000;
        auto frame = document.copy(0, top, 1920, 1080);
        // The color marker lets the receiver identify motion even when an
        // older frame was still in flight at the programmed transition.
        QPainter(&frame).fillRect(1840, 1000, 64, 64,
            QColor(phase & 1 ? 240 : 16, phase & 2 ? 240 : 16, phase & 4 ? 240 : 16));
        return frame;
    }

    QImage capture(int ms, bool refresh)
    {
        int phase = 0;
        while (phase < 5 && ms >= boundaries[phase + 1]) ++phase;
        if (!refresh && phase == lastPhase && !(phase & 1)) return {};
        lastPhase = phase;
        return page(phase, phase & 1 ? ms - boundaries[phase] : 0);
    }

    void report(int height, int kbps)
    {
        // Decode a copy of the actual received stream after the timed run.
        // Pixel comparisons never delay the real worker's ACKs.
        struct Stats {
            int count = 0, bytes = 0, peak = 0, keys = 0;
            qint64 first = 0, last = 0, maxGap = 0;
            double startError = 0, endError = 0;
        } stats[6];
        codec::VideoDecoder decoder;
        // Only the deterministic synthetic test document is eligible for
        // export. Keep native resolution for pixel-for-pixel inspection.
        const auto output = qEnvironmentVariable("SR_STILL_PREVIEW");
        const bool preview = !output.isEmpty() && !offset && height == 1080;
        QImage first, last;
        int previous = -1;
        for (const auto &sample : samples) {
            auto image = decoder.decode(sample.packet, false);
            QCOMPARE(image.height(), height);
            auto tag = image.pixelColor(1872 * height / 1080, 1032 * height / 1080);
            int phase = (tag.red() > 128) + 2 * (tag.green() > 128) + 4 * (tag.blue() > 128);
            QVERIFY(phase < 6 && phase >= previous);
            previous = phase;
            auto &s = stats[phase];
            if (preview && !phase) {
                if (!s.count) first = image;
                last = image;
            }
            if (!(phase & 1)) s.endError = textError(page(phase), image);
            if (!s.count) {
                s.first = sample.ms;
                s.startError = s.endError;
            } else {
                s.bytes += int(sample.packet.size());
                s.peak = std::max(s.peak, int(sample.packet.size()));
                s.keys += idr(sample.packet);
                s.maxGap = std::max(s.maxGap, sample.ms - s.last);
            }
            ++s.count;
            s.last = sample.ms;
        }
        for (int i : {0, 2, 4}) {
            const auto &s = stats[i];
            const auto &motion = stats[i + 1];
            QVERIFY(s.count && motion.count);
            QVERIFY(s.count <= 9);
            QCOMPARE(s.keys, 0);
            qInfo() << "still" << height << kbps << offset << i << s.startError << s.endError
                    << s.count - 1 << s.bytes << s.peak << s.keys << s.last - boundaries[i]
                    << motion.first - boundaries[i + 1] << motion.maxGap << motion.count;
        }
        if (preview) {
            const QDir directory(output);
            QVERIFY(first.save(directory.filePath("first.png")));
            QVERIFY(last.save(directory.filePath("settled.png")));
            QVERIFY(page(0).save(directory.filePath("reference.png")));
        }
    }
};
