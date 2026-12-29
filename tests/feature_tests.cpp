#include "audio.h"
#include "devices.h"
#include "filetransfer.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include "session.h"
#include <sr/stream_control.h>
#include <QDir>
#include <QFileInfo>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>
#include <utility>

using sr::session::StreamControl;

namespace {
const QString loop = QStringLiteral("127.0.0.1");
const QList<lan::Endpoint> endpoints{{QHostAddress::LocalHost, 8}};

struct RelayPair {
    const QByteArray key = relay::nonce();
    RelayServer server{key};
    Session host{endpoints, 0}, viewer{endpoints, 0};
    QString address() const { return loop + ':' + QString::number(server.serverPort()); }
    bool start()
    {
        if (!server.listen(QHostAddress::LocalHost, 0)) return false;
        host.hostRelay(address(), QString::fromLatin1(key.toHex()));
        return true;
    }
};

QByteArray pattern(int size)
{
    QByteArray bytes(size, Qt::Uninitialized);
    for (int i = 0; i < size; ++i) bytes[i] = char((i * 37 + i / 123) & 255);
    return bytes;
}

bool save(const QString &path, const QByteArray &bytes)
{
    QFile out(path);
    return out.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && out.write(bytes) == bytes.size() && out.flush();
}
}

class FeatureTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY2(lan::initTls(), "Qt OpenSSL plugin and OpenSSL 3 required");
    }

    void relayCredentialsAndRejection()
    {
        RelayPair pair;
        QVERIFY(pair.start());
        QTRY_COMPARE(pair.host.state(), Session::Listening);
        const auto code = pair.host.code();
        QVERIFY(!lan::normalizeCode(code).isEmpty());

        auto wrongKey = pair.key;
        wrongKey[0] ^= 1;
        Session secondHost(endpoints, 0);
        secondHost.hostRelay(pair.address(), QString::fromLatin1(wrongKey.toHex()));
        QCOMPARE(secondHost.state(), Session::Registering);
        QTRY_COMPARE(secondHost.state(), Session::Idle);
        QVERIFY(!secondHost.notice().isEmpty());

        auto wrongCode = code;
        wrongCode[0] = code[0] == 'A' ? 'B' : 'A';
        pair.viewer.joinRelay(pair.address(), wrongCode);
        QCOMPARE(pair.viewer.state(), Session::Connecting);
        QTRY_COMPARE(pair.viewer.state(), Session::Idle);
        QVERIFY(!pair.viewer.notice().isEmpty());
        QCOMPARE(pair.host.state(), Session::Listening);
        QCOMPARE(pair.host.code(), code);

        pair.viewer.joinRelay(pair.address(), code.toLower());
        QTRY_COMPARE(pair.host.state(), Session::Authorizing);
        QTRY_COMPARE(pair.viewer.state(), Session::Waiting);
        QVERIFY(pair.host.code().isEmpty());
        pair.host.reject();
        QTRY_COMPARE(pair.viewer.state(), Session::Idle);
        QVERIFY2(pair.viewer.notice().contains("拒绝"), qPrintable(pair.viewer.notice()));
        QCOMPARE(pair.host.state(), Session::Idle);

        pair.viewer.joinRelay(pair.address(), code);
        QCOMPARE(pair.viewer.state(), Session::Connecting);
        QTRY_COMPARE(pair.viewer.state(), Session::Idle);
        QCOMPARE(pair.host.state(), Session::Idle);
    }

    void relayMediaConsentAndBackpressure()
    {
        RelayPair pair;
        auto &host = pair.host;
        auto &viewer = pair.viewer;
        QVERIFY(pair.start());
        QTRY_COMPARE(host.state(), Session::Listening);
        viewer.joinRelay(pair.address(), host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QTRY_COMPARE(viewer.state(), Session::Waiting);
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy sound(&viewer, &Session::audioReceived);
        audio::PcmBlock pcm{};
        pcm.fill(1234);
        const auto packet = audio::encode(pcm);
        QVERIFY(!host.audioAllowed());
        host.sendAudio(packet);
        host.sendFrame("before grant");
        host.approve(false, true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!viewer.controlAllowed());
        QVERIFY(host.audioAllowed() && viewer.audioAllowed());
        QCOMPARE(frames.count(), 0);
        QCOMPARE(sound.count(), 0);
        host.sendAudio(packet);
        QTRY_COMPARE(sound.count(), 1);
        QCOMPARE(sound.first().first().toByteArray(), packet);

        // Video follows the muted packet in the same TLS stream and acts as
        // a barrier, avoiding sleep-based assertions about absent signals.
        viewer.setMuted(true);
        QVERIFY(viewer.muted());
        host.sendAudio(packet);
        // Larger than the relay's 256 KiB socket buffers and the maximum
        // in-flight byte budget. The ACK must release the sender.
        const auto frame = pattern(2 * 1024 * 1024 + 41);
        QTRY_VERIFY(host.canSendFrame());
        host.sendFrame(frame);
        QTRY_COMPARE(frames.count(), 1);
        QCOMPARE(frames.first().first().toByteArray(), frame);
        QCOMPARE(sound.count(), 1);
        QVERIFY(!host.canSendFrame());
        // A drained loopback socket does not mean that the viewer decoded
        // this frame. During a prolonged lack of feedback, do not enqueue
        // stale sound. Resume on the next valid ACK without renegotiating.
        viewer.setMuted(false);
        QTest::qWait(550);
        pcm.fill(2345);
        const auto stale = audio::encode(pcm);
        QVERIFY(stale != packet);
        host.sendAudio(stale);
        viewer.frameDecoded();
        QTRY_VERIFY(host.canSendFrame());
        host.sendAudio(packet);
        QTRY_COMPARE(sound.count(), 2);
        QCOMPARE(sound.last().first().toByteArray(), packet);

        // Block the local write queue and revoke while audio is deferred.
        // The following frame acts as a barrier for the audio-stop message.
        QTRY_VERIFY(host.canSendFrame());
        host.sendFrame(frame);
        host.sendAudio(packet);
        host.stopAudio();
        QTRY_VERIFY(!viewer.audioAllowed());
        QTRY_COMPARE(frames.count(), 2);
        viewer.frameDecoded();
        QVERIFY(!host.audioAllowed());
        QTRY_VERIFY(host.canSendFrame());
        host.sendAudio(packet);
        host.sendFrame("after revocation");
        QTRY_COMPARE(frames.count(), 3);
        viewer.frameDecoded();
        QCOMPARE(sound.count(), 2);
        QCOMPARE(viewer.state(), Session::Viewing);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void relayWithDelayedFeedback()
    {
        if (qEnvironmentVariableIntValue("SR_RELAY_BENCHMARK") != 1) return;
        // Real TCP relay, TLS, CPU codec and audio messages. Only the clock
        // for returning decoded-frame ACKs is delayed (FIFO, 105-215 ms).
        RelayPair pair;
        auto &host = pair.host;
        auto &viewer = pair.viewer;
        host.configureVideo(1080, 30, 3, 1, true);
        QVERIFY(pair.start());
        QTRY_COMPARE(host.state(), Session::Listening);
        viewer.joinRelay(pair.address(), host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false, true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.viaRelay());
        codec::VideoEncoder encoder;
        codec::VideoDecoder decoder;
        QImage frame(1920, 1080, QImage::Format_RGB32);
        frame.fill(Qt::darkGray);
        audio::PcmBlock pcm;
        pcm.fill(500);
        const auto sound = audio::encode(pcm);
        QQueue<qint64> due;
        QElapsedTimer clock;
        QEventLoop events;
        int frames = 0, sentAudio = 0, receivedAudio = 0, minHeight = 1080;
        bool invalid = false;
        connect(&viewer, &Session::frameReceived, &events, [&](const QByteArray &packet) {
            const auto image = decoder.decode(packet, false);
            if (image.isNull()) { invalid = true; events.quit(); return; }
            minHeight = std::min(minHeight, image.height());
            ++frames;
            const auto now = clock.elapsed();
            const auto deadline = now + 105 + qAbs(500 - now % 1000) * 110 / 500;
            due.enqueue(due.isEmpty() ? deadline : std::max(deadline, due.back()));
        });
        connect(&viewer, &Session::audioReceived, &events, [&](const QByteArray &packet) {
            if (sound != packet) invalid = true;
            ++receivedAudio;
        });
        clock.start();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        qint64 nextVideo = 0, nextAudio = 0;
        connect(&tick, &QTimer::timeout, &events, [&] {
            const auto now = clock.elapsed();
            while (!due.isEmpty() && due.head() <= now) {
                due.dequeue();
                viewer.frameDecoded();
            }
            if (now >= 15000) return; // drain the last frames
            if (now >= nextAudio) {
                host.sendAudio(sound);
                ++sentAudio;
                nextAudio = std::max(nextAudio + 10, now + 1);
            }
            if (now < nextVideo || !host.canSendFrame()) return;
            const auto config = host.videoSettings();
            QPainter draw(&frame);
            draw.fillRect(int(now / 3 % 1400), int(now / 5 % 700), 500, 350,
                          QColor::fromHsv(int(now / 8 % 360), 160, 215));
            draw.end();
            const auto bytes = encoder.encode(frame, config);
            if (bytes.isEmpty()) { invalid = true; events.quit(); return; }
            host.sendFrame(bytes);
            nextVideo = now + 1000 / config.fps;
        });
        tick.start(1);
        QTimer::singleShot(15500, Qt::PreciseTimer, &events, &QEventLoop::quit);
        events.exec();
        tick.stop();
        qInfo() << "relay" << encoder.backend() << "decoded fps" << frames / 15.0
                << "min height" << minHeight << "audio received/sent" << receivedAudio
                << sentAudio << "profile" << host.streamInfo();
        QVERIFY(!invalid);
        QCOMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(minHeight, 1080);
        QVERIFY(frames > 0 && sentAudio > 0 && due.isEmpty());
        if (qEnvironmentVariableIntValue("SR_REQUIRE_CPU_H264") == 1)
            QVERIFY(encoder.backend().startsWith("H.264"));
        QCOMPARE(receivedAudio, sentAudio);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }

    void relayFilesBothDirections()
    {
        QTemporaryDir a, b;
        QVERIFY(a.isValid() && b.isValid());
        const QString name = QStringLiteral("回环 测试.bin");
        const auto bytes = pattern(256 * 1024 + 37);
        QVERIFY(save(a.filePath(name), bytes));
        const auto source = QUrl::fromLocalFile(a.filePath(name));
        RelayPair pair;
        QVERIFY(pair.start());
        QTRY_COMPARE(pair.host.state(), Session::Listening);
        pair.viewer.joinRelay(pair.address(), pair.host.code());
        QTRY_COMPARE(pair.host.state(), Session::Authorizing);
        QTRY_COMPARE(pair.viewer.state(), Session::Waiting);
        auto *tx = pair.host.transfer();
        auto *rx = pair.viewer.transfer();
        QVERIFY(!tx->offer(source));
        QVERIFY(!rx->offer(source));
        pair.host.approve(true);
        QTRY_COMPARE(pair.viewer.state(), Session::Viewing);

        // Remote clicks may not choose a local path or approve a transfer.
        tx->setPanelOpen(true);
        QSignalSpy inputs(&pair.host, &Session::inputReceived);
        QSignalSpy guarded(&pair.host, &Session::filePanelInput);
        QSignalSpy releases(&pair.host, &Session::releaseRequested);
        pair.viewer.sendInput({wire::Input::Down, 1});
        pair.viewer.releaseInput();
        QTRY_COMPARE(releases.count(), 1);
        QCOMPARE(inputs.count(), 0);
        QCOMPARE(guarded.count(), 1);
        tx->setPickerOpen(true);
        QCOMPARE(releases.count(), 2);
        pair.viewer.sendInput({wire::Input::Move, 0, 12, 34});
        pair.viewer.sendInput({wire::Input::Down, 1});
        pair.viewer.releaseInput();
        QTRY_COMPARE(releases.count(), 3);
        QCOMPARE(guarded.count(), 1);
        QCOMPARE(inputs.count(), 0);
        tx->setPanelOpen(false);
        QVERIFY(!tx->pickerOpen());
        pair.viewer.sendInput({wire::Input::Move, 0, 12, 34});
        QTRY_COMPARE(inputs.count(), 1);

        QVERIFY(tx->offer(source));
        QTRY_VERIFY(rx->pending());
        rx->cancel();
        QTRY_VERIFY(!tx->busy());
        QVERIFY(!QFileInfo::exists(b.filePath(name)));

        for (int direction = 0; direction < 2; ++direction) {
            if (direction) std::swap(tx, rx);
            const QString filename = direction ? QStringLiteral("reverse.bin") : name;
            const auto &from = direction ? b : a;
            const auto &to = direction ? a : b;
            if (direction) QVERIFY(save(from.filePath(filename), bytes));
            QVERIFY(tx->offer(QUrl::fromLocalFile(from.filePath(filename))));
            QTRY_VERIFY(rx->pending());
            QCOMPARE(rx->name(), filename);
            QCOMPARE(rx->total(), bytes.size());
            // The source directory already contains the offered filename.
            QVERIFY(!rx->accept(QUrl::fromLocalFile(from.path())));
            QVERIFY(rx->pending());
            QVERIFY(!QFileInfo::exists(to.filePath(filename)));
            QVERIFY(rx->accept(QUrl::fromLocalFile(to.path())));
            QTRY_VERIFY(!tx->busy() && !rx->busy());
            QCOMPARE(rx->completed(), bytes.size());
            QCOMPARE(tx->completed(), bytes.size());
            QFile result(to.filePath(filename));
            QVERIFY(result.open(QIODevice::ReadOnly));
            QCOMPARE(result.readAll(), bytes);
            QCOMPARE(pair.host.state(), Session::Sharing);
            QCOMPARE(pair.viewer.state(), Session::Viewing);
        }

        // Interrupt a fresh transfer after consent but before committing it.
        QTemporaryDir interrupted;
        QVERIFY(interrupted.isValid());
        QVERIFY(tx->offer(source));
        QTRY_VERIFY(rx->pending());
        QVERIFY(rx->accept(QUrl::fromLocalFile(interrupted.path())));
        pair.host.stop();
        QTRY_COMPARE(pair.viewer.state(), Session::Idle);
        QVERIFY(!tx->active() && !rx->active());
        QVERIFY(QDir(interrupted.path()).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void lanAudioNotGranted()
    {
        Session host(endpoints, 0);
        host.host(loop);
        QCOMPARE(host.state(), Session::Listening);
        Session viewer(endpoints, host.listeningPort());
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.controlAllowed());
        QVERIFY(!host.audioAllowed() && !viewer.audioAllowed());
        QSignalSpy sound(&viewer, &Session::audioReceived);
        QSignalSpy frames(&viewer, &Session::frameReceived);
        host.sendAudio(audio::encode({}));
        host.sendFrame("video only");
        QTRY_COMPARE(frames.count(), 1);
        viewer.frameDecoded();
        QCOMPARE(sound.count(), 0);
        QCOMPARE(viewer.state(), Session::Viewing);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }

    void streamWindowAndBackpressure()
    {
        StreamControl stream;
        stream.reset({1440, 60, 20000}, true);
        QVERIFY(stream.ready(0, 0));
        QVERIFY(!stream.ready(0, 512 * 1024));
        QVERIFY(!stream.ack(0));
        QCOMPARE(stream.window(), 2);
        QVERIFY(stream.push(0, 1000, false));
        QVERIFY(stream.push(1, 1000, false));
        QVERIFY(!stream.ready(2, 0));
        QVERIFY(stream.ack(100));
        QCOMPARE(stream.delay(), 100);
        QCOMPARE(stream.window(), 8); // 60 fps * 100 ms plus two frames
        QVERIFY(stream.ready(100, 0));
        QVERIFY(stream.ack(101));

        // Even with room in the frame window, outstanding bytes can stop capture.
        QVERIFY(stream.push(200, 2 * 1024 * 1024, false));
        QVERIFY(!stream.ready(201, 0));
        QVERIFY(!stream.stalled(10200));
        QVERIFY(stream.stalled(10201));
        QVERIFY(stream.ack(10201));
        QVERIFY(!stream.stalled(10202));
        QVERIFY(stream.ready(10202, 0));

        stream.reset({1440, 240, 80000}, true);
        QVERIFY(stream.push(0, 1000, false));
        QVERIFY(stream.ack(150));
        QCOMPARE(stream.window(), StreamControl::MaxFrames);
        for (int i = 0; i < StreamControl::MaxFrames; ++i) {
            QVERIFY(stream.ready(200 + i, 0));
            QVERIFY(stream.push(200 + i, 1000, false));
        }
        QVERIFY(!stream.ready(300, 0));
        QVERIFY(!stream.push(300, 1000, false));
        QVERIFY(stream.ack(350));
        QVERIFY(stream.ready(350, 0));
        stream.reset({}, true);
        QVERIFY(!stream.ack(351));
        QCOMPARE(stream.delay(), -1);
    }

    void streamAdaptationAndRecovery()
    {
        const sr::session::VideoSettings target{1440, 240, 10000};
        StreamControl stream;
        stream.reset(target, true);
        QVERIFY(stream.push(0, 1000, false));
        QVERIFY(stream.ack(10));
        stream.sample(1000, 0);
        QCOMPARE(stream.level(), 0);
        QVERIFY(stream.push(1050, 1000, false));
        QVERIFY(stream.ack(1150)); // A single late frame isn't congestion.
        stream.sample(2000, 0);
        QCOMPARE(stream.level(), 0);
        stream.sample(3000, 256 * 1024);
        QCOMPARE(stream.level(), 0);
        stream.sample(4000, 256 * 1024);
        QCOMPARE(stream.level(), 1);
        QVERIFY(stream.current().bitrateKbps < target.bitrateKbps);
        stream.sample(5000, 256 * 1024); // Let the encoder change settle.
        QCOMPARE(stream.level(), 1);
        for (int i = 6; i <= 27; ++i) stream.sample(i * 1000, 256 * 1024);
        QCOMPARE(stream.level(), 6);
        QCOMPARE(stream.current().bitrateKbps, 400);
        QCOMPARE(stream.current().fps, 12);
        QCOMPARE(stream.current().height, 360);
        QVERIFY(stream.target() == target);
        for (int i = 28; i <= 35; ++i) stream.sample(i * 1000, 0);
        QCOMPARE(stream.level(), 6); // Idle samples alone do not prove recovery.
        for (int i = 1; i <= 36; ++i) {
            const int now = 35000 + i * 1000;
            QVERIFY(stream.push(now - 10, 1000, false));
            QVERIFY(stream.ack(now));
            stream.sample(now, 0);
            QCOMPARE(stream.level(), 6 - (i + 1) / 6);
        }
        QVERIFY(stream.current() == target);
        stream.reset(target, false);
        stream.sample(1000, 512 * 1024);
        QVERIFY(stream.current() == target);
        QVERIFY(!stream.ready(1000, 512 * 1024));
    }

    void jpegPacing()
    {
        StreamControl stream;
        stream.reset({1080, 60, 8000, false, true}, false);
        // At 8 Mbit/s the budget for 100,000 bytes takes 100 ms.
        QVERIFY(stream.push(100, 100000, true));
        QVERIFY(stream.ack(101));
        QVERIFY(!stream.ready(199, 0));
        QVERIFY(stream.ready(200, 0));
        QVERIFY(stream.push(200, 2 * 1024 * 1024, true));
        QVERIFY(stream.ack(210));
        QVERIFY(!stream.ready(1199, 0));
        QVERIFY(stream.ready(1200, 0)); // Long pauses capped at one second.
        QVERIFY(stream.push(1200, 100000, false));
        QVERIFY(stream.ack(1201));
        QVERIFY(stream.ready(1201, 0));
    }

    void settingsValidation()
    {
        Session session(endpoints, 0);
        QSignalSpy changes(&session, &Session::profileChanged);
        session.configureVideo(1440, 240, 100, 0, true);
        const codec::VideoSettings target{1440, 240, 100000, true, false, {}, false, true};
        QVERIFY(session.videoSettings() == target);
        session.configureVideo(900, 60, 12, 1, false);
        for (const int fps : {14, 241}) session.configureVideo(720, fps, 12, 1, false);
        for (const int mbps : {0, 101}) session.configureVideo(720, 60, mbps, 1, false);
        for (const int mode : {-1, 4}) session.configureVideo(720, 60, 12, mode, false);
        QCOMPARE(changes.count(), 1);
        QVERIFY(session.videoSettings() == target);
        QVERIFY(session.adaptive());
        session.configureVideo(720, 15, 1, 3, false);
        QCOMPARE(session.codecMode(), 3);
        QVERIFY(session.videoSettings().hardware && !session.videoSettings().hevc);
        session.configureVideo(720, 15, 1, 1, false);
        QCOMPARE(session.codecMode(), 1);
        QCOMPARE(session.targetMbps(), 1);
        QVERIFY(!session.adaptive());
        QVERIFY(!session.videoSettings().adaptive);
        session.configureVideo(1080, 120, 20, 2, true);
        QVERIFY(session.videoSettings().jpegOnly);
        QVERIFY(session.videoSettings().adaptive);
        session.host(loop);
        QCOMPARE(session.state(), Session::Listening);
        session.configureVideo(1440, 60, 25, 0, true);
        QCOMPARE(session.targetFps(), 120);
        QCOMPARE(session.targetHeight(), 1080);
        session.stop();
    }

    void devicesPersistence()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("settings/devices.json");
        Devices book(path);
        QSignalSpy changes(&book, &Devices::changed);
        QVERIFY(book.entries().isEmpty());
        QVERIFY(book.save(-1, "  Office  ", " 192.168.0.9 ", false).isEmpty());
        QVERIFY(book.save(-1, "家用电脑", "Demo.Example", true).isEmpty());
        QCOMPARE(book.entries().first().toMap().value("label").toString(), "Office");
        QCOMPARE(book.entries().last().toMap().value("address").toString(), "demo.example:45874");
        QVERIFY(book.entries().last().toMap().value("relay").toBool());
        const auto before = book.entries();
        QVERIFY(!book.save(-1, "office", "10.0.0.5", false).isEmpty());
        QVERIFY(!book.save(-1, "  ", "10.0.0.5", false).isEmpty());
        QVERIFY(!book.save(-1, "external", "203.0.113.10", false).isEmpty());
        QVERIFY(!book.save(-1, "invalid", "relay.example:0", true).isEmpty());
        QVERIFY(!book.remove(7).isEmpty());
        QCOMPARE(book.entries(), before);
        QCOMPARE(changes.count(), 2);
        Devices reopened(path);
        QCOMPARE(reopened.entries(), before);
        QVERIFY(reopened.save(0, "Workshop", "10.1.0.2", false).isEmpty());
        QVERIFY(reopened.remove(1).isEmpty());
        Devices after(path);
        QCOMPARE(after.entries().size(), 1);
        const auto entry = after.entries().first().toMap();
        QCOMPARE(entry.value("label").toString(), "Workshop");
        QCOMPARE(entry.value("address").toString(), "10.1.0.2");
        QVERIFY(!entry.value("relay").toBool());
        QCOMPARE(entry.size(), 3);
    }

    void devicesFilterInvalidRecords()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("mixed.json");
        QVERIFY(save(path, R"([
            {"label":"bad","address":"not-an-ip","relay":false},
            {"label":"bad2","address":"relay.example:65536","relay":true},
            {"label":"valid","address":"172.20.1.8","relay":false,"code":"unused"}
        ])"));
        Devices book(path);
        QCOMPARE(book.entries().size(), 1);
        const auto entry = book.entries().first().toMap();
        QCOMPARE(entry.value("label").toString(), "valid");
        QVERIFY(!entry.contains("code"));
        const auto broken = dir.filePath("broken.json");
        QVERIFY(save(broken, "{"));
        QVERIFY(Devices(broken).entries().isEmpty());
    }

    void relayAddressParsing()
    {
        const auto dns = relay::parse(" Relay-1.Example ");
        QVERIFY(dns);
        QCOMPARE(dns->host, "relay-1.example");
        QCOMPARE(dns->port, relay::Port);
        const auto ip = relay::parse("127.0.0.1:65535");
        QVERIFY(ip);
        QCOMPARE(ip->display(), "127.0.0.1:65535");
        for (const auto *bad : {"", ":443", "example:0", "example:65536", "example:00443",
                "example:abc", "::1", "https://relay.example", "a..b", "-bad.example",
                "999.0.0.1", "0.0.0.0", "255.255.255.255", "224.0.0.1"})
            QVERIFY2(!relay::parse(bad), bad);
    }
};

QTEST_GUILESS_MAIN(FeatureTests)
#include "feature_tests.moc"
