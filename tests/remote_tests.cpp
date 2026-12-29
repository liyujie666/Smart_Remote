#include "codec.h"
#include "session.h"
#include <QtTest>

using namespace wire;
namespace {
const QString loop = QStringLiteral("127.0.0.1");
const QList<lan::Endpoint> endpoints{{QHostAddress::LocalHost, 8}};

QImage pattern()
{
    QImage test(1920, 1080, QImage::Format_RGB32);
    QRandomGenerator random(50);
    for (int y = 0; y < test.height(); ++y) {
        auto *line = reinterpret_cast<quint32 *>(test.scanLine(y));
        for (int x = 0; x < test.width(); ++x)
            line[x] = random.generate() | 0xff000000;
    }
    return test;
}
}

class RemoteTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY2(lan::initTls(), "Qt OpenSSL plugin and OpenSSL 3 required");
    }

    void guardedExit()
    {
        Session host(endpoints, 0);
        QVERIFY(host.requestExit());
        QVERIFY(!host.confirmExit());
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.requestExit());
        QSignalSpy releases(&host, &Session::releaseRequested);
        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy panel(&host, &Session::filePanelInput);
        QVERIFY(!host.requestExit());
        QCOMPARE(releases.count(), 1);
        QCOMPARE(host.exitRemaining(), 15);
        QVERIFY(!host.requestExit());
        QCOMPARE(releases.count(), 1);
        viewer.sendInput({Input::Move, 0, 125, 320});
        viewer.sendInput({Input::Down, 1, 125, 320});
        viewer.sendInput({Input::Up, 1, 125, 320});
        viewer.sendInput({Input::KeyDown, 13});
        viewer.releaseInput();
        QTRY_COMPARE(releases.count(), 2);
        QCOMPARE(inputs.count(), 4);
        QVERIFY(host.exitRemaining() > 0);
        host.transfer()->setPanelOpen(true);
        QVERIFY(!host.requestExit());
        viewer.sendInput({Input::Down, 1});
        viewer.releaseInput();
        QTRY_COMPARE(releases.count(), 4);
        QCOMPARE(panel.count(), 1);
        host.transfer()->setPanelOpen(false);
        QTRY_VERIFY(viewer.latency() >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(host.exitRemaining(), 0, 17000);
        QVERIFY(!host.confirmExit());
        QCOMPARE(host.state(), Session::Sharing);
        viewer.sendInput({Input::Move, 0, 10, 20});
        QTRY_COMPARE(inputs.count(), 5);
        QVERIFY(!host.requestExit());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(host.exitRemaining(), 0);
        QVERIFY(!host.confirmExit());

        host.host(loop);
        Session observer(endpoints, host.listeningPort());
        observer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        QTRY_COMPARE(observer.state(), Session::Viewing);
        QVERIFY(!host.controlAllowed());
        QVERIFY(!host.requestExit());
        host.cancelExit();
        QVERIFY(!host.confirmExit());
        QCOMPARE(host.state(), Session::Sharing);
        QVERIFY(!host.requestExit());
        QVERIFY(host.confirmExit());
        QCOMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(observer.state(), Session::Idle);
    }

    void framing()
    {
        QByteArray bytes;
        Message msg{};
        const auto data = pack(Type::Frame, QByteArray("A\0B", 3));
        for (auto c : data) {
            QCOMPARE(take(bytes, msg), Result::NeedMore);
            bytes += c;
        }
        bytes += pack(Type::Ping);
        QCOMPARE(take(bytes, msg), Result::Ready);
        QCOMPARE(msg.type, Type::Frame);
        QCOMPARE(msg.payload, QByteArray("A\0B", 3));
        QCOMPARE(take(bytes, msg), Result::Ready);
        QCOMPARE(msg.type, Type::Ping);
        QVERIFY(bytes.isEmpty());
        for (auto header : {"53520203ffffffff", "5352020400000001", "535202ff00000000",
                            "5352010600000000", "0000010600000000"}) {
            bytes = QByteArray::fromHex(header);
            QCOMPARE(take(bytes, msg), Result::Invalid);
        }
    }

    void largeFrameReleasesBuffer()
    {
        for (const auto &tail : {QByteArray{}, pack(Type::Ping), pack(Type::Frame, "next").left(5)}) {
            const QByteArray payload(1024 * 1024, 'F');
            auto buffer = pack(Type::Frame, payload);
            buffer.append(tail);
            Message message{};
            QCOMPARE(take(buffer, message), Result::Ready);
            QCOMPARE(message.type, Type::Frame);
            QCOMPARE(message.payload, payload);
            QCOMPARE(buffer, tail);
            QVERIFY(buffer.capacity() < payload.size());
            if (tail.size() == 5) {
                buffer.append(pack(Type::Frame, "next").mid(5));
                QCOMPARE(take(buffer, message), Result::Ready);
                QCOMPARE(message.payload, "next");
            }
        }
    }

    void inputs()
    {
        const Input cases[] = {{Input::Move, 0, 0, 65535}, {Input::Down, 2, 237, 921},
            {Input::Up, 1}, {Input::Wheel, 0, 345, 2345, -120}, {Input::KeyDown, 65},
            {Input::KeyUp, 0xa3, 0, 0, 1}};
        for (auto in : cases) QVERIFY(Input::decode(in.encode()) == in);
        const Input invalid[] = {{Input::Move, 1}, {Input::Down, 4}, {Input::Wheel},
            {Input::KeyDown, 0}, {Input::KeyUp, 65, 0, 0, 2}, {Input::Action(88)}};
        for (auto in : invalid) QVERIFY(!Input::decode(in.encode()));
        QVERIFY(!Input::decode("bad"));
    }

    void displayLimits()
    {
        QCOMPARE(encodeDisplayLimit({1920, 1080}), QByteArray::fromHex("07800438"));
        QVERIFY(decodeDisplayLimit(encodeDisplayLimit({1440, 2560})) == QSize(1440, 2560));
        QVERIFY(decodeDisplayLimit(encodeDisplayLimit({0, 0})) == QSize());
        QVERIFY(!decodeDisplayLimit("bad"));
        QVERIFY(!decodeDisplayLimit(QByteArray::fromHex("00000438")));
        QVERIFY(!decodeDisplayLimit(QByteArray::fromHex("ffff0438")));
        QVERIFY(encodeDisplayLimit({1, 1}).isEmpty());
        QVERIFY(pack(Type::DisplayLimit, "short").isEmpty());
        QVERIFY(pack(Type::DesktopMode, "bad").isEmpty());
        QVERIFY(pack(Type::DesktopResult, QByteArray(8, 0)).isEmpty());
        QVERIFY(pack(Type::DesktopResult, QByteArray(10, 0)).isEmpty());
    }

    void legacyHost()
    {
        Listener listener;
        QSslSocket server;
        const auto code = lan::newCode();
        listener.accept = [&](qintptr fd) {
            QVERIFY(server.setSocketDescriptor(fd));
            QVERIFY(lan::configure(&server, lan::normalizeCode(code), true));
            auto tls = server.sslConfiguration();
            tls.setAllowedNextProtocols({});
            server.setSslConfiguration(tls);
            server.startServerEncryption();
        };
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        Session viewer(endpoints, listener.serverPort());
        viewer.join(loop, code);
        QTRY_VERIFY(server.isEncrypted());
        QVERIFY(server.write(pack(Type::Grant, QByteArray(1, 1))) > 0);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!viewer.displayNegotiated());
        QVERIFY(!viewer.canSwitchDisplay());
        viewer.requestDesktopMode({1920, 1080});
        viewer.requestDisplay({1280, 720});
        viewer.releaseInput();
        QTRY_VERIFY(server.bytesAvailable() >= HeaderSize);
        auto buffer = server.readAll();
        Message msg{};
        QCOMPARE(take(buffer, msg), Result::Ready);
        if (msg.type == Type::Ping) {
            QTRY_VERIFY(buffer.size() + server.bytesAvailable() >= HeaderSize);
            buffer += server.readAll();
            QCOMPARE(take(buffer, msg), Result::Ready);
        }
        QCOMPARE(msg.type, Type::Release);
    }

    void legacyViewer()
    {
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        auto tls = viewer.sslConfiguration();
        tls.setAllowedNextProtocols({});
        viewer.setSslConfiguration(tls);
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QVERIFY(!host.videoSettings().hevc);
        QVERIFY(!host.displayNegotiated());
        QTRY_VERIFY(viewer.bytesAvailable() >= HeaderSize + 1);
        QCOMPARE(viewer.readAll(), pack(Type::Grant, QByteArray(1, 1)));
        // Without negotiated support the new message must still be rejected.
        QVERIFY(viewer.write(pack(Type::DisplayLimit, encodeDisplayLimit({800, 600}))) > 0);
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void avcOverride_data()
    {
        QTest::addColumn<int>("sender");
        QTest::addColumn<int>("receiver");
        QTest::newRow("sender-avc") << 3 << 0;
        QTest::newRow("receiver-avc") << 0 << 3;
        QTest::newRow("receiver-software") << 0 << 1;
        QTest::newRow("sender-software") << 1 << 0;
    }

    void avcOverride()
    {
        QFETCH(int, sender);
        QFETCH(int, receiver);
        Session host(endpoints, 0);
        host.configureVideo(1080, 60, 12, sender, true);
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        viewer.configureVideo(1080, 60, 12, receiver, true);
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!host.videoSettings().hevc);
        QVERIFY(host.canSwitchDisplay() && viewer.canSwitchDisplay());
    }

    void hevcNegotiation_data()
    {
        QTest::addColumn<QByteArray>("protocol");
        QTest::addColumn<bool>("hevc");
        QTest::addColumn<bool>("mobile");
        QTest::newRow("android-pre-hevc") << QByteArray("smartremote-text/2") << false << true;
        QTest::newRow("android-hevc") << QByteArray("smartremote-text/3") << true << true;
        QTest::newRow("windows-pre-hevc") << QByteArray("smartremote-update/2") << false << false;
        QTest::newRow("windows-hevc") << QByteArray("smartremote-update/3") << true << false;
    }

    void hevcNegotiation()
    {
        QFETCH(QByteArray, protocol);
        QFETCH(bool, hevc);
        QFETCH(bool, mobile);
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        auto tls = viewer.sslConfiguration();
        tls.setAllowedNextProtocols({protocol, "smartremote-display/1"});
        viewer.setSslConfiguration(tls);
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(viewer.isEncrypted());
        QCOMPARE(viewer.sslConfiguration().nextNegotiatedProtocol(), protocol);
        QCOMPARE(host.videoSettings().hevc, hevc);
        QCOMPARE(host.canSwitchDisplay(), !mobile);
        QCOMPARE(lan::supportsPeerUpdate(viewer), !mobile);
        QCOMPARE(lan::supportsText(viewer), mobile);
        QVERIFY(lan::supportsDesktopLock(viewer));
        QVERIFY(viewer.write(pack(Type::VideoFallback)) > 0);
        if (hevc) {
            QTRY_VERIFY(!host.videoSettings().hevc);
            QCOMPARE(host.state(), Session::Sharing);
        } else {
            QTRY_COMPARE(host.state(), Session::Idle);
        }
    }

    void mobileText_data()
    {
        QTest::addColumn<bool>("control");
        QTest::addColumn<bool>("negotiated");
        QTest::addColumn<bool>("valid");
        QTest::newRow("committed-line") << true << true << true;
        QTest::newRow("view-only") << false << true << true;
        QTest::newRow("legacy") << true << false << true;
        QTest::newRow("malformed") << true << true << false;
    }

    void mobileText()
    {
        QFETCH(bool, control);
        QFETCH(bool, negotiated);
        QFETCH(bool, valid);
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        auto tls = viewer.sslConfiguration();
        QList<QByteArray> protocols{"smartremote-display/1"};
        if (negotiated) protocols.prepend("smartremote-text/1");
        tls.setAllowedNextProtocols(protocols);
        viewer.setSslConfiguration(tls);
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(control);
        QVERIFY(host.displayNegotiated() && !host.canSwitchDisplay());
        QSignalSpy texts(&host, &Session::textReceived);
        QSignalSpy keys(&host, &Session::inputReceived);
        const auto line = QByteArray::fromHex(valid ? "00614f60d83dde00" : "0061d800");
        QVERIFY(viewer.write(pack(Type::Text, line)) > 0);
        if (control && negotiated && valid) {
            QTRY_COMPARE(texts.size(), 1);
            QCOMPARE(texts.front().front().toString(), QStringLiteral("a\u4f60\U0001f600"));
            QCOMPARE(host.state(), Session::Sharing);
        } else {
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(texts.isEmpty());
        }
        QVERIFY(keys.isEmpty());
    }

    void version061OnlyNegotiatesVideo()
    {
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        auto tls = viewer.sslConfiguration();
        tls.setAllowedNextProtocols({"smartremote-display/1"});
        viewer.setSslConfiguration(tls);
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QVERIFY(host.displayNegotiated() && !host.canSwitchDisplay());
        QSignalSpy changes(&host, &Session::desktopModeRequested);
        QVERIFY(viewer.write(pack(Type::DisplayLimit, encodeDisplayLimit({1280, 720}))) > 0);
        QTRY_COMPARE(host.videoSettings().displayLimit, QSize(1280, 720));
        QVERIFY(viewer.write(pack(Type::DesktopMode, encodeDisplayLimit({1280, 720}))) > 0);
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(changes.isEmpty());
    }

    void version073KeepsDesktopWithoutUpdatePackets()
    {
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        auto tls = viewer.sslConfiguration();
        tls.setAllowedNextProtocols({"smartremote-display/2", "smartremote-display/1"});
        viewer.setSslConfiguration(tls);
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QVERIFY(host.canSwitchDisplay());
        QVERIFY(viewer.write(pack(Type::Ping)) > 0);
        const auto expected = pack(Type::Grant, QByteArray(1, 1)) + pack(Type::Pong);
        QTRY_VERIFY(viewer.bytesAvailable() >= expected.size());
        QCOMPARE(viewer.readAll(), expected);
        QVERIFY(viewer.write(pack(Type::RequestUpdate, "1.0.0")) > 0);
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void readOnlyCannotChangeDesktop()
    {
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        QVERIFY(!host.canSwitchDisplay());
        QSignalSpy changes(&host, &Session::desktopModeRequested);
        QVERIFY(viewer.write(pack(Type::DesktopMode, encodeDisplayLimit({1280, 720}))) > 0);
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(changes.isEmpty());
    }

    void desktopChangesAreCoalescedAndCancelled()
    {
        Session host(endpoints, 0);
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        QSignalSpy changes(&host, &Session::desktopModeRequested);
        QSignalSpy admin(&host, &Session::adminRestartRequested);
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        host.requestAdminRestart();
        QVERIFY(admin.isEmpty());
        QVERIFY(viewer.canSwitchDisplay() && host.canSwitchDisplay());
        viewer.requestDesktopMode({1024, 768});
        viewer.requestDesktopMode({1920, 1080});
        QTRY_COMPARE(changes.size(), 1);
        QCOMPARE(changes.first().first().toSize(), QSize(1920, 1080));
        viewer.setProperty("followDisplay", true);
        host.reportDesktopMode({1920, 1080}, {1600, 900}, false);
        QTRY_COMPARE(viewer.desktopPixels(), QSize(1600, 900));
        QVERIFY(!viewer.property("followDisplay").toBool());
        QVERIFY(viewer.notice().contains("1920"));
        viewer.requestDesktopMode({1280, 720});
        QSignalSpy sent(&host, &Session::releaseRequested);
        viewer.releaseInput();
        QTRY_COMPARE(sent.size(), 1);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QTest::qWait(1300);
        QCOMPARE(changes.size(), 1);
        QVERIFY(viewer.desktopPixels().isEmpty());
    }

    void lanPolicy()
    {
        lan::Endpoint ep{QHostAddress("192.168.10.2"), 24};
        QVERIFY(ep.accepts(QHostAddress("192.168.10.103")));
        for (auto ip : {"192.168.10.2", "192.168.11.1", "8.8.8.8", "127.0.0.1", "::1"})
            QVERIFY(!ep.accepts(QHostAddress(ip)));
        ep = {QHostAddress("172.31.0.1"), 12};
        QVERIFY(ep.accepts(QHostAddress("172.16.4.5")));
        QVERIFY(!ep.accepts(QHostAddress("172.32.4.5")));
        auto code = lan::newCode();
        QCOMPARE(code.size(), 29);
        QCOMPARE(lan::normalizeCode(code).size(), 24);
        QCOMPARE(lan::normalizeCode(code.toLower()), lan::normalizeCode(code));
        QVERIFY(lan::normalizeCode(QString(24, 'O')).isEmpty());
        QVERIFY(lan::normalizeCode(" ").isEmpty());
        Session user({ep}, 0);
        user.join("172.32.1.5", code);
        QCOMPARE(user.state(), Session::Idle);
        user.host("0.0.0.0");
        QCOMPARE(user.state(), Session::Idle);
    }

    void jpegBounds()
    {
        QImage image(2700, 4800, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        const auto decoded = codec::decode(codec::encode(image));
        QCOMPARE(decoded.size(), QSize(1080, 1920));
        QVERIFY(decoded.pixelColor(20,20).green() > 240);
        QVERIFY(codec::decode("not jpeg").isNull());
        QVERIFY(codec::decode(QByteArray(MaxJpeg + 1, 'x')).isNull());
        QBuffer out;
        out.open(QIODevice::WriteOnly);
        QVERIFY(image.save(&out, "JPEG"));
        QVERIFY(codec::decode(out.data()).isNull());
    }

    void invalidKeyAndRetry()
    {
        Session host(endpoints, 0);
        host.host(loop);
        QCOMPARE(host.state(), Session::Listening);
        Session client(endpoints, host.listeningPort());
        client.join(loop, lan::newCode());
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), Session::Idle, 3000);
        QCOMPARE(host.state(), Session::Listening);
        auto first = host.code();
        client.join(loop, first);
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 3000);
        QTRY_COMPARE(client.state(), Session::Waiting);
        QVERIFY(host.code().isEmpty());
        host.reject();
        QCOMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(client.state(), Session::Idle);
        QVERIFY(client.notice().contains("拒绝"));
        host.host(loop);
        QVERIFY(host.code() != first);
        host.stop();
        QCOMPARE(host.state(), Session::Idle);
    }

    void failClosedAfterRepeatedErrors()
    {
        Session host(endpoints, 0);
        host.host(loop);
        Session client(endpoints, host.listeningPort());
        for (int i = 0; i < 5; ++i) {
            client.join(loop, lan::newCode());
            QTRY_COMPARE(client.state(), Session::Idle);
        }
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(host.code().isEmpty());
    }

    void rejectEarlyAndReadOnlyInput()
    {
        for (bool approvedReadOnly : {false, true}) {
            Session host(endpoints, 0);
            host.host(loop);
            QSignalSpy inputs(&host, &Session::inputReceived);
            QSslSocket client;
            QVERIFY(lan::configure(&client, lan::normalizeCode(host.code()), false));
            client.connectToHostEncrypted(loop, host.listeningPort());
            QTRY_COMPARE(host.state(), Session::Authorizing);
            QTRY_VERIFY(client.isEncrypted());
            if (approvedReadOnly) host.approve(false);
            QVERIFY(client.write(pack(Type::Input, Input{Input::Down, 1}.encode())) > 0);
            QTRY_COMPARE(host.state(), Session::Idle);
            QCOMPARE(inputs.count(), 0);
        }
    }

    void endToEnd()
    {
        Session host(endpoints, 0);
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy releases(&host, &Session::releaseRequested);
        QSignalSpy frames(&viewer, &Session::frameReceived);
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QTRY_COMPARE(viewer.state(), Session::Waiting);
        const QByteArray jpeg = codec::encode(pattern());
        QVERIFY(jpeg.size() > 256 * 1024);
        host.sendFrame(jpeg);
        viewer.sendInput({Input::Down, 1});
        QVERIFY(!host.canSendFrame());
        QCOMPARE(inputs.size(), 0);
        QCOMPARE(frames.size(), 0);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.controlAllowed());
        host.sendFrame(jpeg);
        host.sendFrame("ignored");
        QVERIFY(!host.canSendFrame());
        QTRY_COMPARE(frames.size(), 1);
        auto bytes = frames.takeFirst().at(0).toByteArray();
        QCOMPARE(bytes, jpeg);
        QVERIFY(codec::decode(bytes).size() == QSize(1920, 1080));
        viewer.frameDecoded();
        QTRY_VERIFY(host.canSendFrame());
        const Input event{Input::Wheel, 0, 41230, 32156, -120};
        viewer.sendInput(event);
        viewer.releaseInput();
        QTRY_COMPARE(inputs.count(), 1);
        QVERIFY(inputs.first().first().value<Input>() == event);
        QTRY_COMPARE(releases.count(), 1);
        QTRY_VERIFY(viewer.latency() >= 0);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(releases.count(), 2);
        QCOMPARE(viewer.state(), Session::Idle);
        QVERIFY(host.code().isEmpty());
        QVERIFY(!host.controlAllowed());
    }

    void readOnlyHostStops()
    {
        Session host(endpoints, 0);
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        QSignalSpy frames(&viewer, &Session::frameReceived);
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        host.sendFrame("frame");
        QTRY_COMPARE(frames.size(), 1);
        QVERIFY(!viewer.controlAllowed());
        QVERIFY(viewer.displayNegotiated() && host.displayNegotiated());
        viewer.requestDisplay({640, 480});
        viewer.requestDisplay({1280, 720});
        QTRY_COMPARE(host.videoSettings().displayLimit, QSize(1280, 720));
        viewer.sendInput({Input::Down, 1});
        viewer.frameDecoded();
        QTRY_VERIFY(host.canSendFrame());
        viewer.requestDisplay({});
        QTRY_VERIFY(host.videoSettings().displayLimit.isEmpty());
        QCOMPARE(host.targetHeight(), 1080);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }

    void switchRolesWithoutRestart()
    {
        // Reuse the very same Session. An unacknowledged frame, mute, active
        // mouse button or desktop request must not cross a role change.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Session first(endpoints, 0, dir.filePath("first.dat"));
        first.host(loop);
        QVERIFY(first.listeningPort());
        Session client(endpoints, first.listeningPort(), dir.filePath("client.dat"));
        client.configureVideo(720, 30, 8, 2, false);
        QSignalSpy frames(&client, &Session::frameReceived);
        QSignalSpy releases(&first, &Session::releaseRequested);
        QSignalSpy inputs(&first, &Session::inputReceived);
        client.join(loop, first.code());
        QTRY_COMPARE(first.state(), Session::Authorizing);
        first.approve(true, true);
        QTRY_COMPARE(client.state(), Session::Viewing);
        QVERIFY(client.audioAllowed() && client.canSwitchDisplay());
        client.setMuted(true);
        client.requestDesktopMode({1280, 720});
        client.sendInput({Input::Down, 1});
        QTRY_COMPARE(inputs.count(), 1);
        first.sendFrame("abandoned");
        QTRY_COMPARE(frames.count(), 1);
        first.stop();
        QTRY_COMPARE(client.state(), Session::Idle);
        QCOMPARE(releases.count(), 1);
        QVERIFY(!client.muted() && !client.audioAllowed() && !client.controlAllowed());

        client.host(loop);
        QCOMPARE(client.state(), Session::Listening);
        Session observer(endpoints, client.listeningPort(), dir.filePath("observer.dat"));
        QSignalSpy received(&observer, &Session::frameReceived);
        QSignalSpy acks(&client, &Session::frameAcknowledged);
        QSignalSpy blocked(&client, &Session::inputReceived);
        observer.join(loop, client.code());
        QTRY_COMPARE(client.state(), Session::Authorizing);
        QVERIFY(!client.canSendFrame());
        client.approve(false, false);
        QTRY_COMPARE(observer.state(), Session::Viewing);
        QVERIFY(!client.audioAllowed() && !client.canSwitchDisplay());
        QCOMPARE(client.targetHeight(), 720);
        QCOMPARE(client.targetFps(), 30);
        QCOMPARE(client.targetMbps(), 8);
        QCOMPARE(client.codecMode(), 2);
        QVERIFY(!client.adaptive() && client.canSendFrame());
        client.frameDecoded(); // late callback from the previous role
        observer.sendInput({Input::Down, 1});
        client.sendFrame("new");
        QTRY_COMPARE(received.count(), 1);
        observer.frameDecoded();
        QTRY_COMPARE(acks.count(), 1);
        QCOMPARE(blocked.count(), 0);
        observer.stop();
        QTRY_COMPARE(client.state(), Session::Idle);

        client.host(loop);
        observer.join(loop, client.code());
        QTRY_COMPARE(client.state(), Session::Authorizing);
        client.reject();
        QTRY_COMPARE(observer.state(), Session::Idle);
        QVERIFY(!client.controlAllowed() && !client.audioAllowed() && !client.canSendFrame());
    }

    void stalledViewer()
    {
        Session host(endpoints, 0);
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        QSignalSpy frames(&viewer, &Session::frameReceived);
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        host.sendFrame("stalled");
        QTRY_COMPARE(frames.count(), 1);
        // Neither endpoint acknowledges the frame. Valid heartbeats alone must
        // not keep a stuck screen and input session alive.
        QTRY_VERIFY_WITH_TIMEOUT(viewer.latency() >= 0, 2500);
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Idle, 13500);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!host.controlAllowed());
    }
};

QTEST_GUILESS_MAIN(RemoteTests)
#include "remote_tests.moc"
