#include "codec.h"
#include "mfencoder.h"
#include "protocol.h"
#include "screencontent.h"
#include "video.h"
#include <QPainter>
#include <QtTest>
#include <algorithm>
#include <array>
#include <numeric>

using namespace codec;

namespace {
QByteArray redIdr()
{
    // One synthetic red 128x128 IDR, generated with FFmpeg's color filter.
    return QByteArray::fromBase64(
        "AAAAAWdkAAyssgQI2AiAAAADAIAAADxHihUkAAAAAWjrw8siwAAAAWWIhAS//ujJ"
        "/MsrL+PUN7NGKbNJpxzCPR0w6vUco/HkPppnUBn43/tc7vePAAHUAaUkWi+B");
}

int firstSliceType(QByteArrayView packet)
{
    for (qsizetype i = 0; i + 3 < packet.size(); ++i) {
        if (packet[i] || packet[i + 1] || packet[i + 2] != 1) continue;
        const int type = packet[i + 3] & 31;
        if (type == 1 || type == 5) return type;
    }
    return 0;
}
}

class VideoTests final : public QObject {
    Q_OBJECT
private slots:
    void screenContent()
    {
        // Two 32x16 tiles with opposite ink polarities, plus a partial
        // tile, incomplete last row and padding not owned by the filter.
        constexpr int width = 70, stride = 80, height = 17;
        std::array<quint8, stride * height> input{};
        input.fill(31);
        for (int r = 0; r < 16; ++r) {
            auto row = input.data() + r * stride;
            std::fill(row + 32, row + 64, 225);
            for (int j = 0; j < 32; j += 8) {
                row[j] = 160;
                row[32 + j] = 80;
            }
        }
        ScreenContent scene;
        auto check = [&](bool reduced) {
            auto y = input;
            scene.process(y.data(), width, height, stride, 128, 30, reduced);
            if (!reduced) QVERIFY(y == input); // Native at ample bitrate.
            else {
                QVERIFY(y[0] > 160 && y[0] <= 186);
                QVERIFY(y[32] < 80 && y[32] >= 54);
                QCOMPARE(y[1], 31);
                QCOMPARE(y[33], 225);
                for (int i = 0; i < int(y.size()); ++i)
                    if (i / stride >= 16 || i % stride >= 64) QCOMPARE(y[i], input[i]);
            }
        };
        check(false);
        for (int i = 0; i < 4; ++i) check(true);
        QVERIFY(!scene.textDesktop());
        check(true);
        QVERIFY(scene.textDesktop());
        // A flat field, a smooth ramp and a checkerboard are not text.
        for (int n = 0; n < 12; ++n) {
            auto y = input;
            for (int i = 0; i < int(y.size()); ++i)
                y[i] = n % 3 == 0 ? 128 : n % 3 == 1 ? 16 + 2 * (i % stride) : (i % 2 ? 214 : 25);
            const auto original = y;
            scene.process(y.data(), width, height, stride, 128, 30, true);
            QVERIFY(y == original);
            if (!n) QVERIFY(scene.textDesktop());
        }
        QVERIFY(!scene.textDesktop());
    }

    void strokeAlignment()
    {
        for (int shift = 0; shift < 2; ++shift) {
            ScreenContent scene;
            std::array<quint8, 32 * 16> y{};
            for (int n = 0; n < 6; ++n) {
                y.fill(31);
                for (int j = shift; j < int(y.size()); j += 8)
                    y[j] = y[j + 1] = 160;
                scene.process(y.data(), 32, 16, 32, 128, 30, true);
                QCOMPARE(y[shift], 181);
                QCOMPARE(y[shift + 1], 181);
                QCOMPARE(y[shift + 2], 31);
            }
            QVERIFY(scene.textDesktop());
        }
    }

    void nativeStrokeContrast()
    {
        // At 1:1 a one-pixel stem must stay on its own column. A constant
        // background would hide any horizontal drift in the YUV conversion.
        for (const int width : {1920, 1366}) {
            QImage page(width, 128, QImage::Format_RGB32);
            page.fill(Qt::black);
            QPainter painter(&page);
            for (int x = 8; x < width; x += 16)
                painter.fillRect(x, 0, 1, page.height(), Qt::white);
            painter.end();
            VideoEncoder encoder;
            VideoDecoder decoder;
            const auto packet = encoder.encode(page, {1080, 30, 12000, false});
            QVERIFY(!packet.isEmpty());
            if (packet.startsWith("\xff\xd8")) QSKIP("No H.264 software encoder");
            const auto image = decoder.decode(packet, false);
            QCOMPARE(image.size(), page.size());
            for (int x = 8; x < width - 1; x += 16) {
                const int stem = qGreen(image.pixel(x, 64));
                const int side = std::max(qGreen(image.pixel(x - 1, 64)), qGreen(image.pixel(x + 1, 64)));
                QVERIFY2(stem - side > 180, qPrintable(QString("width %1, x %2, contrast %3")
                    .arg(width).arg(x).arg(stem - side)));
            }
        }
    }

    void textProfileTransition()
    {
        VideoEncoder encoder;
        VideoDecoder receiver;
        QImage page(1920, 1080, QImage::Format_RGB32);
        page.fill(QColor(28, 28, 28));
        for (int r = 0; r < page.height(); ++r) {
            auto p = reinterpret_cast<QRgb *>(page.scanLine(r));
            for (int x = 0; x < page.width(); x += 8) p[x] = qRgb(180, 180, 180);
        }
        const auto reference = page.copy();
        for (int i = 0; i < 8; ++i)
            QCOMPARE(receiver.decode(encoder.encode(page), false).size(), page.size());
        if (encoder.backend().contains("MF") && !encoder.backend().contains("FFmpeg")
            && qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_DETAIL") != 1) {
            QVERIFY(encoder.textDesktop());
            VideoSettings next{1080, 30, 1800};
            next.textProfile = true;
            const bool limit = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_HRD") != 1;
            for (int i = 0; i < 12; ++i) {
                const auto packet = encoder.encode(page, next);
                QCOMPARE(receiver.decode(packet, false).size(), page.size());
                if (!i && limit && encoder.textDesktop()) {
                    QCOMPARE(firstSliceType(packet), 5);
                    QCOMPARE(encoder.counters().starts, 2u);
                }
            }
            if (limit && encoder.textDesktop()) QCOMPARE(encoder.counters().starts, 2u);
        }
        QVERIFY(page == reference);
        encoder.reset();
        QVERIFY(!encoder.textDesktop());
    }

    void boundsAndInvalidPackets()
    {
        QCOMPARE(frameSize({3840, 2160}, 1440), QSize(2560, 1440));
        QCOMPARE(frameSize({2160, 3840}, 720), QSize(720, 1280));
        QCOMPARE(frameSize({3840, 2160}, 9999), QSize(2560, 1440));
        QCOMPARE(frameSize({1366, 768}, 1080), QSize(1366, 768));
        VideoEncoder encoder;
        QVERIFY(encoder.encode({}).isEmpty());
        VideoDecoder decoder;
        for (const auto &bad : {QByteArray(), QByteArray("garbage"), QByteArray::fromHex("000001654381"),
                               QByteArray(wire::MaxJpeg + 1, '\0')})
            QVERIFY(decoder.decode(bad).isNull());
        // A syntactically valid, unusually wide 2562x64 IDR fits the total
        // pixel budget but exceeds the negotiated maximum on one axis.
        const auto invalidSize = QByteArray::fromBase64(
            "AAAAAWdkAB+ssgBQk8R4CIAAAAMAgAAAPEeMGSQAAAABaOvDyyLAAAABZYiEBL/+6Mn8yysv49Q3s0Yp"
            "s0mnHMI9HTDq9Ryj5DaMReURDAAAAwAAAwAAAwAAAwAAAwAAd8p0IaqI4cP9B4AAAAMAAAMAAA1QAAADAAB3AAADAAANmQ==");
        QVERIFY(decoder.decode(invalidSize, false).isNull());
    }

    void viewerDisplayBounds()
    {
        const QSize desktop(3840, 2160);
        // A 1280 x 720 logical screen at 150% represents 1920 x 1080 pixels.
        const QSize physical = QSize(1280, 720) * 1.5;
        QCOMPARE(frameSize(desktop, 1440, physical), QSize(1920, 1080));
        QCOMPARE(frameSize(desktop, 720, physical), QSize(1280, 720));
        QCOMPARE(frameSize(desktop, 360, physical), QSize(640, 360));
        QCOMPARE(frameSize({1366, 768}, 1440, physical), QSize(1366, 768));
        QCOMPARE(frameSize(desktop, 1440, {}), QSize(2560, 1440));
        QCOMPARE(frameSize({2560, 1080}, 1440, {1280, 1024}), QSize(1280, 540));
        QCOMPARE(frameSize({1080, 1920}, 1440, {1920, 960}), QSize(540, 960));
        QCOMPARE(frameSize(desktop, 1440, {960, 1920}), QSize(960, 540));
        QCOMPARE(frameSize({1080, 1920}, 1440, {720, 1280}), QSize(720, 1280));
    }

    void switchViewerDisplayOnSameFrame()
    {
        QImage frame(1600, 900, QImage::Format_RGB32);
        frame.fill(Qt::darkBlue);
        const struct { QSize limit, expected; } steps[] = {
            {{}, frame.size()}, {{1920, 1080}, frame.size()},
            {{640, 480}, {640, 360}}, {{640, 1024}, {640, 360}},
            {{96, 128}, {96, 54}}, // Too short for H.264. Exercise JPEG fallback.
            {{}, frame.size()}
        };
        for (bool jpegOnly : {false, true}) {
            VideoEncoder encoder;
            VideoDecoder decoder;
            VideoSettings settings{1080, 60, 12000, false, jpegOnly};
            // The desktop does not change as the viewer switches monitors
            // and then returns to following the host.
            for (const auto &[limit, expected] : steps) {
                settings.displayLimit = limit;
                const auto packet = encoder.encode(frame, settings);
                QVERIFY(!packet.isEmpty());
                if (jpegOnly || expected.height() < 64) QVERIFY(packet.startsWith("\xff\xd8"));
                const auto decoded = decoder.decode(packet, false);
                QCOMPARE(decoded.size(), expected);
            }
        }
    }

    void jpegBudget()
    {
        QImage frame(1280, 720, QImage::Format_RGB32);
        QRandomGenerator random(42);
        for (int y = 0; y < frame.height(); ++y) {
            auto *row = reinterpret_cast<QRgb *>(frame.scanLine(y));
            for (int x = 0; x < frame.width(); ++x) row[x] = 0xff000000 | random.generate();
        }
        VideoEncoder encoder;
        const auto high = encoder.encode(frame, {720, 60, 14000, false, true});
        const auto low = encoder.encode(frame, {720, 60, 800, false, true});
        QVERIFY(high.startsWith("\xff\xd8"));
        QVERIFY(low.size() < high.size());
        VideoDecoder decoder;
        QCOMPARE(decoder.decode(low).size(), frame.size());
        QCOMPARE(decoder.decode(high).size(), frame.size());
        frame = QImage(1440, 2560, QImage::Format_RGB32);
        frame.fill(Qt::green);
        QCOMPARE(decoder.decode(encoder.encode(frame, {1440, 60, 20000, false, true})).size(),
                 frame.size());
    }

    void cpuDesktop()
    {
        // An IDE-like canvas with a moving window. The CPU path must produce
        // the first frame without needing to submit a second desktop image.
        QImage canvas(1920, 1080, QImage::Format_RGB32);
        canvas.fill(QColor(23, 28, 38));
        QPainter draw(&canvas);
        QRandomGenerator random(17);
        for (int y = 20; y < 1070; y += 18)
            for (int x = 20; x < 1880; x += 80)
                draw.fillRect(x, y, random.bounded(15, 70), 8, QColor(135, 155, 190));
        draw.end();
        const bool bench = qEnvironmentVariableIntValue("SR_VIDEO_BENCHMARK") == 1;
        const int count = bench ? 120 : 6;
        for (bool jpeg : {true, false}) {
            VideoEncoder encoder;
            VideoDecoder decoder;
            VideoSettings settings{1080, 30, 3000, false, jpeg};
            qint64 bytes = 0, encodeNs = 0;
            QElapsedTimer clock;
            for (int i = 0; i < count; ++i) {
                QImage frame = canvas;
                QPainter painter(&frame);
                const int x = (i * 19) % 1300;
                painter.fillRect(x, 200, 610, 500, QColor(210, 220, 240));
                painter.end();
                clock.start();
                const auto packet = encoder.encode(frame, settings);
                encodeNs += clock.nsecsElapsed();
                QVERIFY(!packet.isEmpty());
                if (jpeg) QVERIFY(packet.startsWith("\xff\xd8"));
                if (!jpeg && qEnvironmentVariableIntValue("SR_REQUIRE_CPU_H264") == 1)
                    QVERIFY2(!packet.startsWith("\xff\xd8"), "No low-latency H.264 software encoder");
                const auto image = decoder.decode(packet, false);
                QCOMPARE(image.size(), frame.size());
                QVERIFY(image.pixelColor(x + 40, 240).green() > 170);
                if (i && x > 0) QVERIFY(image.pixelColor(x - 10, 247).green() < 195);
                bytes += packet.size();
            }
            qInfo() << encoder.backend() << "1080p CPU frames" << count
                    << "avg bytes" << bytes / count << "mean encode ms" << encodeNs / 1e6 / count;
        }
    }

    void softwareDecode()
    {
        // This covers H.264 even on CI machines with no hardware encoder.
        const auto idr = redIdr();
        VideoDecoder decoder;
        auto decoded = decoder.decode(idr, false);
        QCOMPARE(decoded.size(), QSize(128, 128));
        QVERIFY(decoder.backend().contains("CPU"));
        decoder.reset();
        QVERIFY(decoder.backend().isEmpty());
        QVERIFY(decoded.pixelColor(50, 50).red() > 240);
        QCOMPARE(decoder.decode(idr).size(), decoded.size());
    }

    void hiddenFrameSurvivesRestore()
    {
        VideoDecoder decoder;
        const auto idr = redIdr();
        const auto expected = decoder.decode(idr, false);
        QVERIFY(!expected.isNull());
        std::array<DisplayFrame, 4> held;
        for (auto &frame : held) {
            QVERIFY(decoder.decodeQueued(idr, false, false, {}, frame, false,
                                         VideoDecoder::Presentation::DeferSoftware));
            QVERIFY(!frame.isNull());
            QVERIFY(frame.picture && frame.image.isNull());
            QCOMPARE(frame.size(), expected.size());
        }
        QCOMPARE(decoder.decode(idr, false), expected);
        decoder.reset();
        for (const auto &frame : held) QCOMPARE(frame.toImage(), expected);
    }

    void softwareDecodeBacklog()
    {
        VideoDecoder decoder;
        const auto idr = redIdr();
        std::array<QImage, 6> pending;
        for (int i = 0; i < int(pending.size()); ++i) {
            auto &image = pending[i];
            image = decoder.decode(idr, false);
            QCOMPARE(image.size(), QSize(128, 128));
            for (int j = 0; j < i; ++j) QVERIFY(image.constBits() != pending[j].constBits());
            image.setPixel(0, 0, qRgb(i, 50, 100));
        }
        // Keep one pooled and one temporary frame alive. Returning other
        // temporary frames must leave only the first cached slot available.
        const auto *firstSlot = pending[0].constBits();
        pending[0] = {};
        for (int i = 2; i < 5; ++i) pending[i] = {};
        auto reused = decoder.decode(idr, false);
        QVERIFY(reused.constBits() == firstSlot);
        decoder.reset();
        QVERIFY(reused.pixelColor(0, 0).red() > 240);
        QCOMPARE(pending[1].pixel(0, 0), qRgb(1, 50, 100));
        QCOMPARE(pending[5].pixel(0, 0), qRgb(5, 50, 100));
    }

    void streamAndReconfigure()
    {
        VideoEncoder encoder;
        VideoDecoder decoder, software;
        QImage frame(2560, 1440, QImage::Format_RGB32);
        QSize previous;
        for (const auto settings : {VideoSettings{1080, 60, 12000}, VideoSettings{1440, 60, 24000},
                                    VideoSettings{1440, 144, 32000}, VideoSettings{720, 30, 3000},
                                    VideoSettings{720, 30, 1000}, VideoSettings{360, 12, 400},
                                    VideoSettings{720, 30, 1000, false}}) {
            const auto target = frameSize(frame.size(), settings.height);
            // A size change must start an independently decodable stream.
            // Rate changes can keep using the previous reference picture.
            if (target != previous) software.reset();
            previous = target;
            for (int i = 0; i < 4; ++i) {
                const QColor color(30, 40 + 45 * i, 190);
                frame.fill(color);
                const auto packet = encoder.encode(frame, settings);
                QVERIFY(!packet.isEmpty());
                QVERIFY(packet.size() <= wire::MaxJpeg);
                auto image = decoder.decode(packet);
                QCOMPARE(image.size(), target);
                QVERIFY(qAbs(image.pixelColor(100, 50).green() - color.green()) < 12);
                auto cpu = software.decode(packet, false);
                QCOMPARE(cpu.size(), target);
                QVERIFY(qAbs(cpu.pixelColor(80, 50).blue() - color.blue()) < 12);
                if (i == 0)
                    qInfo() << target << settings.fps << settings.bitrateKbps
                            << encoder.backend() << decoder.backend();
            }
        }
        encoder.reset();
        QVERIFY(encoder.backend().isEmpty());
    }

    void bitrateAndCodecChanges()
    {
        VideoEncoder encoder;
        VideoDecoder decoder;
        QImage frame(1920, 1080, QImage::Format_RGB32);
        const VideoSettings steps[] = {
            {1080, 60, 12000}, {1080, 60, 9000}, {1080, 60, 6000},
            {1080, 60, 9000}, {1080, 60, 12000},
            {1080, 60, 12000, false}, {1080, 60, 9000, false},
            {1080, 60, 9000, false, true}, {1080, 60, 9000, false},
            {1080, 60, 12000, false}
        };
        int x = 0;
        for (const auto &settings : steps) {
            // Keep one receiver through every transition. The marker must
            // move on the very first packet, even after a codec restart.
            frame.fill(Qt::black);
            x += 128;
            QPainter(&frame).fillRect(x, 100, 96, 96, Qt::white);
            const auto packet = encoder.encode(frame, settings);
            QVERIFY(!packet.isEmpty());
            if (!settings.hardware) QVERIFY(encoder.backend().contains("CPU"));
            if (settings.jpegOnly) QVERIFY(packet.startsWith("\xff\xd8"));
            else if (!settings.hardware && qEnvironmentVariableIntValue("SR_REQUIRE_CPU_H264") == 1)
                QVERIFY(!packet.startsWith("\xff\xd8"));
            const auto image = decoder.decode(packet, false);
            QCOMPARE(image.size(), frame.size());
            QVERIFY(image.pixelColor(x + 48, 148).green() > 180);
            QVERIFY(image.pixelColor(x - 80, 148).green() < 75);
        }
        const auto counts = encoder.counters();
        qInfo() << "H.264 starts / live rate changes / rejected" << counts.starts
                << counts.retunes << counts.rejectedRetunes;
        // Opt-in for machines with both hardware and software live-rate MFTs.
        // Switching to CPU and returning from JPEG each require a new stream.
        if (qEnvironmentVariableIntValue("SR_REQUIRE_LIVE_RATE") == 1) {
            QCOMPARE(counts.starts, 3u);
            QCOMPARE(counts.retunes, 6u);
            QCOMPARE(counts.rejectedRetunes, 0u);
        }
        encoder.reset();
        QCOMPARE(encoder.counters().starts, 0u);
        QCOMPARE(encoder.counters().retunes, 0u);
    }

    void burstBudget()
    {
        QCOMPARE(hrdBytes(1800, 30), 72000);
        QCOMPARE(hrdBytes(1800, 30, 200), 45000);
        QCOMPARE(hrdBytes(3600, 45), 144000);
        QCOMPARE(hrdBytes(12000, 60), 150000);
        QCOMPARE(hrdBytes(12000, 60, 320, 120000), 120000);
        QCOMPARE(hrdBytes(1800, 30, 200, 120000), 45000);
        // A high target at low FPS still needs two average pictures.
        QVERIFY(hrdBytes(100000, 15) >= 2 * (100000 * 1000 / (15 * 8)));
    }

    void cadenceAndRestart()
    {
        // The 60->45 step can keep its H.264 references. Going to 15 fps
        // exceeds the nominal timebase guard and must produce a fresh IDR.
        VideoEncoder encoder;
        VideoDecoder receiver;
        QImage frame(1280, 720, QImage::Format_RGB32);
        for (int fps : {60, 45, 15}) {
            frame.fill(QColor(100, 2 * fps, 180));
            const auto packet = encoder.encode(frame, {720, fps, 3600, false});
            const auto image = receiver.decode(packet, false);
            QCOMPARE(image.size(), frame.size());
            QVERIFY(qAbs(image.pixelColor(240, 180).green() - 2 * fps) < 16);
            if (fps == 15) {
                VideoDecoder fresh;
                QCOMPARE(fresh.decode(packet, false).size(), frame.size());
            }
        }
        if (qEnvironmentVariableIntValue("SR_REQUIRE_LIVE_RATE") == 1) {
            const auto counts = encoder.counters();
            QCOMPARE(counts.starts, 2u);
            QCOMPARE(counts.retunes, 1u);
            QCOMPARE(counts.rejectedRetunes, 1u);
        }
    }

    void refinementEligibility()
    {
        VideoEncoder encoder;
        QImage frame(1280, 720, QImage::Format_RGB32);
        frame.fill(Qt::darkGray);
        QVERIFY(encoder.refine({}).isEmpty());
        for (auto settings : {VideoSettings{720, 30, 1800, false},
                              VideoSettings{720, 30, 1800, true, true}}) {
            const auto packet = encoder.encode(frame, settings);
            QVERIFY(!packet.isEmpty());
            if (settings.jpegOnly) QVERIFY(packet.startsWith("\xff\xd8"));
            QVERIFY(encoder.refine(settings).isEmpty());
        }
    }

    void staticRefinement()
    {
        const bool strict = qEnvironmentVariableIntValue("SR_REQUIRE_LIVE_RATE") == 1;
        const VideoSettings settings{720, 30, 1800};
        VideoEncoder encoder;
        VideoDecoder receiver;
        QImage frame(1280, 720, QImage::Format_RGB32);
        frame.fill(Qt::black);
        QPainter(&frame).fillRect(64, 64, 96, 96, Qt::white);
        const auto first = encoder.encode(frame, settings);
        QCOMPARE(receiver.decode(first, false).size(), frame.size());
        if (strict) QCOMPARE(firstSliceType(first), 5);

        // Simulate the grabber reusing its BGRA storage. Refinements must
        // keep the old marker until the next real frame is submitted.
        frame.fill(Qt::black);
        QPainter(&frame).fillRect(320, 64, 96, 96, Qt::white);
        auto changed = settings;
        ++changed.bitrateKbps;
        QVERIFY(encoder.refine(changed).isEmpty());
        changed = settings;
        changed.displayLimit = {640, 360};
        QVERIFY(encoder.refine(changed).isEmpty());
        QCOMPARE(encoder.counters().retunes, 0u);

        int extras = 0;
        for (; extras < 12; ++extras) {
            const auto packet = encoder.refine(settings);
            if (packet.isEmpty()) break;
            if (strict) QCOMPARE(firstSliceType(packet), 1);
            const auto image = receiver.decode(packet, false);
            QCOMPARE(image.size(), frame.size());
            QVERIFY(image.pixelColor(112, 112).green() > 180);
            QVERIFY(image.pixelColor(368, 112).green() < 75);
        }
        QVERIFY(encoder.refine(settings).isEmpty());
        if (strict) {
            // A simple marker leaves enough byte budget to hit the count cap.
            QCOMPARE(extras, 4);
            QCOMPARE(encoder.counters().retunes, 1u);
        }
        const auto next = encoder.encode(frame, settings);
        const auto resumed = receiver.decode(next, false);
        QCOMPARE(resumed.size(), frame.size());
        QVERIFY(resumed.pixelColor(112, 112).green() < 75);
        QVERIFY(resumed.pixelColor(368, 112).green() > 180);
        if (strict) {
            QCOMPARE(firstSliceType(next), 1);
            QCOMPARE(encoder.counters().retunes, 2u); // Return to motion bitrate.
            QCOMPARE(encoder.counters().starts, 1u);
            QCOMPARE(encoder.counters().rejectedRetunes, 0u);

            // Real captures reset the per-pause budget but not the GOP total.
            // Confirm eligibility just before the guard and refusal inside it.
            const int guard = settings.fps * 2 - 3;
            for (int sent = 2 + extras; sent < guard - 1; ++sent) {
                const auto packet = encoder.encode(frame, settings);
                QCOMPARE(firstSliceType(packet), 1);
                QCOMPARE(receiver.decode(packet, false).size(), frame.size());
            }
            const auto last = encoder.refine(settings);
            QCOMPARE(firstSliceType(last), 1);
            QCOMPARE(receiver.decode(last, false).size(), frame.size());
            QVERIFY(encoder.refine(settings).isEmpty());
            QCOMPARE(encoder.counters().starts, 1u);
        }
        encoder.reset();
        QCOMPARE(encoder.counters().starts, 0u);
        QVERIFY(encoder.refine(settings).isEmpty());
    }

    void motionAndTiming()
    {
        // Extended runs are opt-in. This measures codec calls only, excluding
        // capture, transport, display and target-FPS pacing.
        const bool benchmark = qEnvironmentVariableIntValue("SR_VIDEO_BENCHMARK") == 1;
        const int count = benchmark ? 180 : 4;
        for (const QSize size : {QSize(1366, 768), QSize(1920, 1080), QSize(2560, 1440)}) {
            VideoEncoder encoder;
            VideoDecoder decoder;
            const VideoSettings settings{size.height() == 1440 ? 1440 : 1080, 60,
                                         size.height() == 1440 ? 24000 : 12000};
            QImage frame(size, QImage::Format_RGB32);
            frame.fill(Qt::darkGray);
            QElapsedTimer timer;
            QList<qint64> encodeUs, decodeUs;
            QImage first;
            for (int i = benchmark ? -12 : 0; i < count; ++i) {
                QPainter painter(&frame);
                const QRect block((i + 12) * 45 % size.width(), (i + 12) * 25 % size.height(),
                                  size.width() / 5, size.height() / 6);
                painter.fillRect(block, QColor::fromHsv((i + 12) * 10 % 360, 200, 230));
                painter.end();
                timer.start();
                const auto packet = encoder.encode(frame, settings);
                const auto encoded = timer.nsecsElapsed() / 1000;
                timer.start();
                auto image = decoder.decode(packet);
                const auto decoded = timer.nsecsElapsed() / 1000;
                QCOMPARE(image.size(), size);
                if (i == 0) first = image;
                if (i >= 0) {
                    encodeUs.append(encoded);
                    decodeUs.append(decoded);
                }
            }
            if (benchmark) {
                auto stats = [](QList<qint64> &samples) {
                    std::sort(samples.begin(), samples.end());
                    const auto sum = std::accumulate(samples.cbegin(), samples.cend(), qint64(0));
                    return QStringLiteral("%1/%2").arg(sum / samples.size())
                        .arg(samples[samples.size() * 95 / 100 - 1]);
                };
                qInfo() << size << encoder.backend() << decoder.backend() << count
                        << "frames; mean/p95 us, encode" << stats(encodeUs)
                        << "decode" << stats(decodeUs);
            }
            decoder.reset();
            // A queued image must keep its original pixels after later frames
            // have used the pool and after the worker has torn down the codec.
            QVERIFY(first.pixelColor(550, 310).green() > 205);
        }
    }
};

QTEST_GUILESS_MAIN(VideoTests)
#include "video_tests.moc"
