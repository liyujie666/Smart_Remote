#include "codec.h"
#include "protocol.h"
#include "video.h"
#include <QPainter>
#include <QtTest>
#include <algorithm>
#include <numeric>

using namespace codec;

class VideoTests final : public QObject {
    Q_OBJECT
private slots:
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
        // One synthetic red 128x128 IDR, generated with FFmpeg's color filter.
        // This covers H.264 even on CI machines with no hardware encoder.
        const auto idr = QByteArray::fromBase64(
            "AAAAAWdkAAyssgQI2AiAAAADAIAAADxHihUkAAAAAWjrw8siwAAAAWWIhAS//ujJ"
            "/MsrL+PUN7NGKbNJpxzCPR0w6vUco/HkPppnUBn43/tc7vePAAHUAaUkWi+B");
        VideoDecoder decoder;
        auto decoded = decoder.decode(idr, false);
        QCOMPARE(decoded.size(), QSize(128, 128));
        QVERIFY(decoder.backend().contains("CPU"));
        decoder.reset();
        QVERIFY(decoder.backend().isEmpty());
        QVERIFY(decoded.pixelColor(50, 50).red() > 240);
        QCOMPARE(decoder.decode(idr).size(), decoded.size());
    }

    void streamAndReconfigure()
    {
        VideoEncoder encoder;
        VideoDecoder decoder, software;
        QImage frame(2560, 1440, QImage::Format_RGB32);
        for (const auto settings : {VideoSettings{1080, 60, 12000}, VideoSettings{1440, 60, 24000},
                                    VideoSettings{1440, 144, 32000}, VideoSettings{720, 30, 3000},
                                    VideoSettings{720, 30, 1000}, VideoSettings{360, 12, 400},
                                    VideoSettings{720, 30, 1000, false}}) {
            // Reconfiguration starts an independent stream. The existing
            // decoder and a freshly started CPU decoder must both follow it.
            software.reset();
            const auto target = frameSize(frame.size(), settings.height);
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
