#include "hevc.h"
#include "gpuvideo.h"
#include "video.h"
#include <QtTest>

using namespace codec;

class HevcCodecTests final : public QObject {
    Q_OBJECT
private slots:
    void annexB()
    {
        const auto sets = QByteArray::fromHex("000000014001aa0000014201bb000000014401cc");
        const auto idr = QByteArray::fromHex("0000012601ab");
        const auto predicted = QByteArray::fromHex("0000010201bc");
        HevcPicture picture;
        const auto initial = sets + idr;
        QVERIFY(hevcPicture(initial, picture));
        QVERIFY(picture.idr);
        // AUD and SEI are picture-specific. Never replay them with an IDR.
        const auto packet = QByteArray::fromHex("0000014601f0") + sets +
                            QByteArray::fromHex("0000014e0180") + QByteArray::fromHex("000000012801af");
        QVERIFY(hevcPicture(packet, picture));
        QVERIFY(picture.idr);
        QCOMPARE(picture.afterAud, 6);
        QCOMPARE(picture.parameterSets.toByteArray(), sets);
        QVERIFY(hevcPicture(idr, picture));
        QVERIFY(picture.idr && picture.parameterSets.isEmpty());
        QVERIFY(hevcPicture(predicted, picture));
        QVERIFY(!picture.idr && picture.parameterSets.isEmpty());
        for (const auto &bad : {sets, sets + predicted, sets.mid(7) + idr, sets + sets + idr,
                                sets + QByteArray(4096, 'x') + idr, sets + QByteArray::fromHex("000001"),
                                QByteArray::fromHex("0000012601"), QByteArray::fromHex("000001260080"),
                                QByteArray::fromHex("000001260104"), QByteArray::fromHex("0000012a0181"),
                                QByteArray::fromHex("000001658081")})
            QVERIFY(!hevcPicture(bad, picture));
        VideoDecoder decoder;
        DisplayFrame out;
        for (const auto &bad : {idr, predicted, sets, QByteArray::fromHex("ffd8ffe0")})
            QVERIFY(!decoder.decodeQueued(bad, false, true, {}, out, true));
    }

    void unavailable()
    {
        VideoEncoder encoder;
        QImage image(640, 360, QImage::Format_RGB32);
        image.fill(Qt::blue);
        VideoSettings settings;
        settings.hevc = true;
        settings.hardware = false;
        QVERIFY(encoder.encode(image, settings).isEmpty());
        settings.hardware = settings.jpegOnly = true;
        QVERIFY(encoder.encode(image, settings).isEmpty());
        settings.jpegOnly = false;
        settings.displayLimit = QSize(96, 54);
        QVERIFY(encoder.encode(image, settings).isEmpty());
        settings.hevc = false;
        QVERIFY(encoder.encode(image, settings).startsWith("\xff\xd8"));
    }

    void hardwareRoundTrip()
    {
        const bool required = qEnvironmentVariableIntValue("SR_TEST_REQUIRE_HEVC") == 1;
        if (!VideoDecoder::supportsHevc() && !required) QSKIP("HEVC Main D3D11 decode unavailable");
        QVERIFY(VideoDecoder::supportsHevc());
        VideoEncoder encoder;
        VideoDecoder decoder;
        VideoSettings settings{720, 60, 4000};
        settings.hevc = true;
        QImage image(1280, 720, QImage::Format_RGB32);
        image.fill(Qt::green);
        auto first = encoder.encode(image, settings);
        if (first.isEmpty() && !required) QSKIP("Single-picture HEVC hardware encode unavailable");
        QVERIFY(!first.isEmpty());
        QVERIFY(encoder.backend().startsWith("H.265"));
        DisplayFrame out;
        QVERIFY(!decoder.decodeQueued(first, false, false, {}, out, true));
        QVERIFY(decoder.decodeQueued(first, false, true, {}, out, true));
        QCOMPARE(out.size(), image.size());
        QVERIFY(out.image.pixelColor(500, 300).green() > 205);
        QVERIFY(decoder.backend().startsWith("H.265 · D3D11"));
        for (int i = 0; i < 6; ++i) {
            if (i == 2) settings.bitrateKbps = 2800;
            image.fill(i % 2 ? Qt::green : Qt::blue);
            const auto next = encoder.encode(image, settings);
            const bool hidden = i >= 1 && i <= 3;
            QVERIFY(decoder.decodeQueued(next, true, true, {}, out, true, hidden ?
                VideoDecoder::Presentation::DeferSoftware : VideoDecoder::Presentation::Immediate));
            QVERIFY(out.surface || !out.image.isNull()); // Never force GPU readback on restore.
            QCOMPARE(out.size(), image.size());
            const auto pixel = out.toImage().pixelColor(500, 300);
            QVERIFY((i % 2 ? pixel.green() : pixel.blue()) > 205);
        }
        // A reset must produce an independently decodable first picture.
        encoder.reset();
        decoder.reset();
        QVERIFY(decoder.decodeQueued(encoder.encode(image, settings), false, true, {}, out, true));
        QCOMPARE(out.size(), image.size());
        settings.hevc = false;
        QCOMPARE(decoder.decode(encoder.encode(image, settings)).size(), image.size());
        settings.hevc = true;
        QVERIFY(decoder.decodeQueued(encoder.encode(image, settings), false, true, {}, out, true));
        QCOMPARE(out.size(), image.size());
    }

    void retainedGpuSurfaces()
    {
        if (qEnvironmentVariableIntValue("SR_TEST_REQUIRE_HEVC") != 1)
            QSKIP("Set SR_TEST_REQUIRE_HEVC=1 to test a full D3D11 display pool");
        VideoEncoder encoder;
        VideoDecoder decoder, reference;
        VideoSettings settings{1080, 60, 12000};
        settings.hevc = true;
        QImage image(1920, 1080, QImage::Format_RGB32);
        QList<DisplayFrame> held;
        QImage first;
        for (int i = 0; i < 2 * settings.fps + 2; ++i) {
            image.fill(qRgb(15 + i, 67, 180 - i));
            const auto bytes = encoder.encode(image, settings);
            DisplayFrame out, cpu;
            QVERIFY(reference.decodeQueued(bytes, false, true, {}, cpu, true));
            QVERIFY(decoder.decodeQueued(bytes, true, true, {}, out, true));
            QVERIFY(!cpu.image.isNull());
            if (i < GpuConverter::Capacity) {
                QVERIFY(out.surface && out.picture);
                if (!i) first = cpu.image;
                held.append(out);
            } else if (i == 2 * settings.fps + 1) {
                QVERIFY(out.surface && out.picture);
                QCOMPARE(out.toImage(), cpu.image);
            } else {
                // All three display slots are still in use. The next frame
                // must decode and fall back without restarting the stream.
                QVERIFY(!out.surface);
                QCOMPARE(out.image, cpu.image);
                if (i == 2 * settings.fps) held.removeLast();
            }
        }
        decoder.reset();
        QCOMPARE(held.first().toImage(), first);
    }

    void longGopAndResize()
    {
        if (qEnvironmentVariableIntValue("SR_TEST_REQUIRE_HEVC") != 1)
            QSKIP("Set SR_TEST_REQUIRE_HEVC=1 to verify periodic IDRs and display changes on hardware");
        VideoEncoder encoder;
        VideoDecoder decoder;
        VideoSettings settings{1440, 30, 7000};
        settings.hevc = true;
        DisplayFrame out;
        for (const QSize size : {QSize(1280, 720), QSize(1920, 1080), QSize(2560, 1440)}) {
            QImage image(size, QImage::Format_RGB32);
            image.fill(Qt::blue);
            int independent = 0;
            for (int i = 0; i < 2 * settings.fps + 2; ++i) {
                image.setPixel(i, 30, qRgb(255, 255, 255));
                const auto bytes = encoder.encode(image, settings);
                HevcPicture picture;
                QVERIFY(hevcPicture(bytes, picture));
                if (picture.idr) {
                    QVERIFY(!picture.parameterSets.isEmpty());
                    if (++independent == 2) decoder.reset();
                } else {
                    QVERIFY(i > 0);
                }
                QVERIFY(decoder.decodeQueued(bytes, false, true, size, out, true));
                if (picture.idr) QCOMPARE(out.size(), size);
            }
            QVERIFY(independent >= 2);
        }
    }
};

QTEST_GUILESS_MAIN(HevcCodecTests)
#include "hevc_codec_tests.moc"
