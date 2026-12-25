#include "audio.h"
#include <QtTest>
#include <QtEndian>
#include <windows.h>
#include <audioclient.h>
#include <cmath>
#include <numbers>

class AudioTests final : public QObject {
    Q_OBJECT

private slots:
    void nativeFloatMix()
    {
        WAVEFORMATEXTENSIBLE ext{};
        ext.Format = {WAVE_FORMAT_EXTENSIBLE, 2, 48000, 384000, 8, 32, 22};
        ext.SubFormat = GUID{STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT};
        ext.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        audio::MixConverter converter;
        QVERIFY(converter.configure(ext.Format));
        const float source[] = {0.5f, -0.25f, 1.25f, -1.25f};
        QByteArray pcm;
        QVERIFY(converter.convert(reinterpret_cast<const unsigned char *>(source), 2, pcm));
        QCOMPARE(pcm.size(), 8);
        QCOMPARE(qFromLittleEndian<qint16>(pcm.constData()), 16384);
        QCOMPARE(qFromLittleEndian<qint16>(pcm.constData() + 2), -8192);
        QCOMPARE(qFromLittleEndian<qint16>(pcm.constData() + 4), 32767);
        QCOMPARE(qFromLittleEndian<qint16>(pcm.constData() + 6), -32768);
        QVERIFY(converter.convert(nullptr, 480, pcm, true));
        QCOMPARE(pcm, QByteArray(1920, 0));
        ext.dwChannelMask = SPEAKER_FRONT_LEFT;
        QVERIFY(!converter.configure(ext.Format));
        QVERIFY(!converter.convert(nullptr, 480, pcm));
        ext.Format.cbSize = 0;
        QVERIFY(!converter.configure(ext.Format));
    }

    void pcmConversionAndResampling()
    {
        audio::MixConverter converter;
        QVERIFY(converter.configure({WAVE_FORMAT_PCM, 2, 48000, 288000, 6, 24, 0}));
        const unsigned char packed[] = {0, 0, 0x40, 0, 0, 0xc0};
        QByteArray pcm;
        QVERIFY(converter.convert(packed, 1, pcm));
        QCOMPARE(pcm.toHex(), "004000c0");
        QVERIFY(converter.configure({WAVE_FORMAT_PCM, 1, 44100, 88200, 2, 16, 0}));
        std::array<qint16, 441> mono;
        mono.fill(12000);
        int total = 0;
        for (int i = 0; i < 10; ++i) {
            QVERIFY(converter.convert(reinterpret_cast<const unsigned char *>(mono.data()), 441, pcm));
            total += int(pcm.size() / 4);
            QVERIFY(pcm.size() > 100);
            const auto left = qFromLittleEndian<qint16>(pcm.constData() + 80);
            const auto right = qFromLittleEndian<qint16>(pcm.constData() + 82);
            QCOMPARE(left, right);
            QVERIFY(left > 7000 && left <= 12000);
        }
        // The streaming filter retains a small tail until the next buffer.
        QVERIFY(total > 4750 && total <= 4800);
        QVERIFY(!converter.configure({WAVE_FORMAT_PCM, 2, 48000, 192000, 2, 16, 0}));
    }

    void stereoRoundTrip()
    {
        audio::PcmBlock input{}, output{};
        for (int i = 0; i < audio::Frames; ++i) {
            const auto angle = 2 * std::numbers::pi * i / audio::Rate;
            input[2 * i] = qint16(23000 * std::sin(440 * angle));
            input[2 * i + 1] = qint16(-17000 * std::cos(860 * angle));
        }
        const auto packet = audio::encode(input);
        QCOMPARE(packet.size(), 485);
        QVERIFY(audio::validPacket(packet));
        QVERIFY(audio::decode(packet, output));
        int error = 0;
        for (size_t i = 0; i < input.size(); ++i) error += std::abs(input[i] - output[i]);
        QVERIFY(error / int(input.size()) < 160);

        audio::PcmBlock silence{};
        QVERIFY(audio::decode(audio::encode(silence), output));
        QVERIFY(output == silence);
        input.fill(-32768);
        for (int i = 1; i < audio::Frames * 2; i += 2) input[i] = 32767;
        QVERIFY(audio::decode(audio::encode(input), output));
        QVERIFY(output == input);
    }

    void malformedPackets()
    {
        audio::PcmBlock pcm{};
        auto packet = audio::encode(pcm);
        QVERIFY(!audio::decode({}, pcm));
        QVERIFY(!audio::decode(packet.chopped(1), pcm));
        QVERIFY(!audio::decode(packet + 'x', pcm));
        for (int offset : {2, 5}) {
            packet[offset] = char(88);
            QVERIFY(audio::decode(packet, pcm));
            packet[offset] = char(89);
            QVERIFY(!audio::validPacket(packet));
            packet[offset] = char(255);
            QVERIFY(!audio::decode(packet, pcm));
            packet[offset] = 0;
        }
    }

    void boundedBacklog()
    {
        audio::PacketQueue queue;
        audio::PcmBlock pcm{};
        QVERIFY(!queue.push("bad", 0));
        for (int i = 1; i <= 100; ++i) {
            pcm.fill(qint16(i));
            QCOMPARE(queue.push(audio::encode(pcm), 10 * i), i == 1);
        }
        for (int i = 101 - audio::PacketQueue::Capacity; i <= 100; ++i) {
            QVERIFY(audio::decode(queue.takeForPlayback(1000, false), pcm));
            QCOMPARE(pcm[0], i);
            QCOMPARE(pcm.back(), i);
        }
        QVERIFY(queue.takeForPlayback(1000, true).isEmpty());
        QVERIFY(queue.push(audio::encode(pcm), 1010));
        QVERIFY(!queue.push(audio::encode(pcm), 1020));
        QCOMPARE(queue.drain(1020).size(), 2);
        QVERIFY(queue.drain(1020).isEmpty());
    }

    void playoutJitterAndExpiry()
    {
        audio::PacketQueue queue;
        const auto tone = audio::encode({});
        QVERIFY(queue.push(tone, 0));
        QVERIFY(queue.takeForPlayback(0, true).isEmpty());
        QVERIFY(!queue.push(tone, 8));
        QCOMPARE(queue.takeForPlayback(8, true), tone);
        QCOMPARE(queue.takeForPlayback(8, false), tone);
        QVERIFY(queue.takeForPlayback(12, false).isEmpty()); // buffered in the device
        QVERIFY(queue.push(tone, 18));
        QCOMPARE(queue.takeForPlayback(18, false), tone);
        QVERIFY(queue.takeForPlayback(40, true).isEmpty()); // actual underrun
        QVERIFY(queue.push(tone, 45));
        QVERIFY(!queue.push(tone, 46));
        QVERIFY(queue.takeForPlayback(48, true).isEmpty());
        QVERIFY(!queue.push(tone, 52));
        QCOMPARE(queue.takeForPlayback(52, true), tone);
        QCOMPARE(queue.takeForPlayback(52, false), tone);
        QCOMPARE(queue.takeForPlayback(62, false), tone);
        QVERIFY(queue.takeForPlayback(82, true).isEmpty());
        QVERIFY(queue.push(tone, 500)); // silence resets the prefill
        QVERIFY(queue.takeForPlayback(500, true).isEmpty());
        QCOMPARE(queue.takeForPlayback(510, true), tone); // lone sound still plays
        QVERIFY(queue.push(tone, 600));
        QVERIFY(queue.takeForPlayback(670, true).isEmpty()); // stale playback
        QVERIFY(queue.push(tone, 710));
        QVERIFY(!queue.push(tone, 780));
        QCOMPARE(queue.drain(790).size(), 1); // stale capture
    }

    void disabledByDefault()
    {
        AudioEngine engine;
        QSignalSpy packets(&engine, &AudioEngine::packetReady);
        QSignalSpy errors(&engine, &AudioEngine::failed);
        engine.play(audio::encode({}));
        engine.setMuted(true);
        engine.setMode(AudioEngine::Playback); // Muted mode never opens a device.
        engine.play(audio::encode({}));
        engine.setMode(AudioEngine::Off);
        engine.setMuted(false);
        QCoreApplication::processEvents();
        QVERIFY(packets.isEmpty());
        QVERIFY(errors.isEmpty());
    }
};

QTEST_GUILESS_MAIN(AudioTests)
#include "audio_tests.moc"
