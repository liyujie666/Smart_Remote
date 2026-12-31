#include "bridge.h"
#include "codec.h"
#include "desktopview.h"
#include "session.h"
#include <QQuickWindow>
#include <QtTest>
#include <windows.h>
#include <wtsapi32.h>
#include <atomic>

using wire::Input;

class LockScreenTests : public QObject {
    Q_OBJECT

    // Dispatch only to the injected adapter. No OS notification, screen
    // capture, real input, display mode change, or workstation lock.
    static void event(Bridge &bridge, WPARAM kind, int sessionOffset = 0) {
        DWORD id = 0;
        QVERIFY(ProcessIdToSessionId(GetCurrentProcessId(), &id));
        MSG msg{};
        msg.message = WM_WTSSESSION_CHANGE;
        msg.wParam = kind;
        msg.lParam = id + sessionOffset;
        bridge.nativeEventFilter({}, &msg, nullptr);
    }

private slots:
    void mobileCursor_data() {
        QTest::addColumn<QByteArray>("protocol");
        QTest::addColumn<bool>("control");
        QTest::newRow("mobile") << QByteArray("smartremote-text/4") << true;
        QTest::newRow("view-only") << QByteArray("smartremote-text/4") << false;
        QTest::newRow("legacy") << QByteArray("smartremote-text/2") << true;
    }

    void mobileCursor() {
        QFETCH(QByteArray, protocol);
        QFETCH(bool, control);
        Session host({{QHostAddress::LocalHost, 8}}, 0);
        host.host("127.0.0.1");
        QQuickWindow window;
        DesktopView local;
        int samples = 0;
        auto handle = LoadCursorW(nullptr, IDC_IBEAM);
        QVERIFY(handle);
        Bridge bridge(host, local, window, [](QString &, bool, bool) { return QImage(); },
            [](const Input &) { return false; }, {}, [&] { ++samples; return quintptr(handle); });
        QList<int> shapes;
        QByteArray buffer;
        bool granted = false, locked = false;
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        auto tls = viewer.sslConfiguration();
        tls.setAllowedNextProtocols({protocol});
        viewer.setSslConfiguration(tls);
        connect(&viewer, &QSslSocket::readyRead, this, [&] {
            buffer += viewer.readAll();
            wire::Message msg;
            while (wire::take(buffer, msg) == wire::Result::Ready) {
                if (msg.type == wire::Type::Grant) granted = true;
                if (msg.type == wire::Type::DesktopLock) locked = msg.payload[0] == 1;
                if (msg.type == wire::Type::CursorShape) {
                    QVERIFY(granted && !locked);
                    shapes.append(int(msg.payload[0]));
                }
            }
        });
        viewer.connectToHostEncrypted("127.0.0.1", host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(control);
        QTRY_VERIFY(granted);
        QCOMPARE(viewer.sslConfiguration().nextNegotiatedProtocol(), protocol);
        if (!control || protocol == "smartremote-text/2") {
            QTest::qWait(140);
            QCOMPARE(samples, 0);
            QVERIFY(shapes.isEmpty());
            return;
        }
        // No video frames or input events. Repeated samples send just one shape.
        QTRY_VERIFY(samples >= 4);
        QTRY_COMPARE(shapes, QList<int>{1});
        handle = LoadCursorW(nullptr, IDC_HAND);
        QTRY_COMPARE(shapes, QList<int>({1, 2}));
        handle = LoadCursorW(nullptr, IDC_ARROW);
        QTRY_COMPARE(shapes, QList<int>({1, 2, 0}));
        event(bridge, WTS_SESSION_LOCK);
        const int before = samples;
        handle = LoadCursorW(nullptr, IDC_IBEAM);
        QTRY_VERIFY(locked);
        QTest::qWait(140);
        QCOMPARE(before, samples);
        QCOMPARE(shapes, QList<int>({1, 2, 0}));
    }

    void dropFramesAfterConsoleSwitch() {
        using sr::console::Binding;
        const Binding origin{101, 5, 3};
        QVERIFY(origin.canDeliverTo(origin, 3));
        // Cached observation still matches, but Windows has moved the console.
        QVERIFY(!origin.canDeliverTo(origin, 4));
        QVERIFY(!origin.canDeliverTo(origin, 0xffffffffu));
        QVERIFY(!origin.canDeliverTo({101, 6, 3}, 3));
        QVERIFY(!origin.canDeliverTo({102, 5, 3}, 3));
        QVERIFY(!origin.canDeliverTo({}, 3));
        QVERIFY(!Binding{}.canDeliverTo(origin, 3));
        // A portable session without the monitor can be on an RDP desktop.
        QVERIFY(Binding{}.canDeliverTo({}, 4));
    }

    void isolatedDesktopAgent() {
        // Real process, anonymous IPC, synthetic pixels. No live service,
        // operating system capture, login, or keyboard events are needed.
        using namespace sr::console;
        const Binding original{100, 2, 7};
        QVERIFY(original.valid());
        QVERIFY(!original.interruptedBy(original));
        QVERIFY(original.interruptedBy({101, 2, 7}));
        QVERIFY(original.interruptedBy({100, 3, 7}));
        QVERIFY(original.interruptedBy({100, 2, 8}));
        QVERIFY(original.interruptedBy({}));
        QVERIFY(!Binding{}.interruptedBy({}));
        QCOMPARE(DesktopAgent({}).grab(false, true).result, DesktopAgent::Result::Failed);
        QVERIFY(DesktopAgent::testPattern());
    }

    void unlockDoesNotReattachAConsole() {
        Session host({{QHostAddress::LocalHost, 8}}, 0);
        QQuickWindow window;
        DesktopView local;
        Bridge bridge(host, local, window, [](QString &, bool, bool) { return QImage(); },
                      [](const Input &) { return false; });
        for (auto boundary : {WTS_REMOTE_CONNECT, WTS_CONSOLE_DISCONNECT,
                              WTS_REMOTE_DISCONNECT, WTS_SESSION_LOGOFF}) {
            host.host("127.0.0.1");
            QCOMPARE(host.state(), Session::Listening);
            event(bridge, boundary);
            QCOMPARE(host.state(), Session::Idle);
            QVERIFY(host.desktopLocked());
            event(bridge, WTS_SESSION_UNLOCK);
            event(bridge, WTS_CONSOLE_CONNECT, 1);
            QVERIFY(host.desktopLocked());
            host.host("127.0.0.1");
            QCOMPARE(host.state(), Session::Idle);
            event(bridge, WTS_CONSOLE_CONNECT);
            QVERIFY(!host.desktopLocked());
            QCOMPARE(host.state(), Session::Idle);
        }
    }

    void localRequestsWaitForUnlock() {
        Session host({{QHostAddress::LocalHost, 8}}, 0);
        QQuickWindow window;
        DesktopView local;
        Bridge bridge(host, local, window, [](QString &, bool, bool) { return QImage(); },
                      [](const Input &) { return false; });
        event(bridge, WTS_SESSION_LOCK);
        host.host("127.0.0.1");
        QCOMPARE(host.state(), Session::Idle);
        event(bridge, WTS_SESSION_UNLOCK);
        host.host("127.0.0.1");
        QCOMPARE(host.state(), Session::Listening);
        event(bridge, WTS_SESSION_LOCK);
        QCOMPARE(host.state(), Session::Idle);
        event(bridge, WTS_SESSION_UNLOCK);
        QVERIFY(!host.desktopLocked());
        QCOMPARE(host.state(), Session::Idle);
    }

    void rejectedUnlockPictureKeepsInputPaused() {
        if (!codec::VideoDecoder::supportsHevc()) QSKIP("Requires an HEVC-capable viewer");
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow a, b;
        DesktopView local, remote;
        std::atomic<bool> allowPicture{false};
        QList<Input> sent;
        Bridge sender(host, local, a, [&](QString &, bool, bool refresh) {
            if (!refresh || !allowPicture) return QImage{};
            QImage image(640, 360, QImage::Format_RGB32);
            image.fill(Qt::cyan);
            return image;
        }, [&](const Input &input) { sent.append(input); return true; });
        Bridge receiver(viewer, remote, b, [](QString &, bool, bool) { return QImage{}; },
                        [](const Input &) { return true; });
        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QVERIFY(host.videoSettings().hevc);
        event(sender, WTS_SESSION_LOCK);
        event(sender, WTS_SESSION_UNLOCK);
        host.sendFrame("HEVCinvalid");
        QTRY_COMPARE(acks.size(), 1);
        QVERIFY(acks.first()[0].toBool());
        QVERIFY(!host.videoSettings().hevc);
        viewer.sendInput({Input::KeyDown, 65});
        QTRY_COMPARE(inputs.size(), 1);
        QVERIFY(sent.isEmpty());
        allowPicture = true;
        QTRY_VERIFY(acks.size() >= 2);
        QCOMPARE(remote.frameSize(), QSize(640, 360));
        viewer.sendInput({Input::KeyDown, 66});
        QTRY_COMPARE(sent.size(), 1);
        QCOMPARE(sent.first().code, 66);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void lockRoundTrip_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("jpeg") << 2;
        QTest::newRow("software") << 1;
    }

    void lockRoundTrip() {
        QFETCH(int, mode);
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(720, 30, 8, mode, false);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow window;
        DesktopView local;
        std::atomic<int> captures{0};
        std::atomic<bool> restored{false};
        QList<Input> sent;
        Bridge bridge(host, local, window, [&](QString &, bool, bool) {
            ++captures;
            QImage image(640, 360, QImage::Format_RGB32);
            image.fill(restored ? Qt::magenta : Qt::cyan);
            return image;
        }, [&](const Input &in) { sent.append(in); return true; });
        codec::VideoDecoder decoder;
        int protectedFrames = 0, initialFrames = 0, newFrames = 0;
        connect(&viewer, &Session::frameReceived, &viewer, [&](const QByteArray &packet) {
            const auto image = decoder.decode(packet, false);
            QVERIFY(!image.isNull());
            const auto pixel = image.pixelColor(12, 12);
            if (image.size() == QSize(960, 540)) {
                QVERIFY(pixel.red() < 55 && pixel.green() < 70 && pixel.blue() < 90);
                ++protectedFrames;
            } else if (pixel.green() > 180 && pixel.red() < 75) {
                QVERIFY(!protectedFrames);
                ++initialFrames;
            } else {
                QVERIFY(pixel.red() > 180 && pixel.green() < 75 && pixel.blue() > 180);
                ++newFrames;
            }
            viewer.frameDecoded();
        });
        QSignalSpy states(&viewer, &Session::stateChanged);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(initialFrames >= 3);
        const int established = states.count();
        QVERIFY(viewer.canSwitchDisplay());
        QSignalSpy capability(&viewer, &Session::displayCapabilityChanged);
        event(bridge, WTS_SESSION_LOCK, 1);
        QVERIFY(!host.desktopLocked());
        viewer.sendInput({Input::KeyDown, 65});
        QTRY_COMPARE(sent.size(), 1);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QFile source(tmp.filePath("sample.txt"));
        QVERIFY(source.open(QIODevice::WriteOnly));
        QCOMPARE(source.write("test"), 4);
        source.close();
        const auto url = QUrl::fromLocalFile(source.fileName());
        QVERIFY(viewer.transfer()->offer(url));
        QTRY_VERIFY(host.transfer()->pending());
        event(bridge, WTS_SESSION_LOCK);
        QVERIFY(host.desktopLocked());
        QCOMPARE(host.state(), Session::Sharing);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.last().action, Input::KeyUp);
        QTRY_VERIFY(protectedFrames > 0);
        QVERIFY(viewer.remoteLocked());
        QVERIFY(!viewer.canSwitchDisplay());
        QCOMPARE(capability.count(), 1);
        QTRY_VERIFY(!viewer.transfer()->busy());
        QVERIFY(!host.transfer()->busy());
        QSignalSpy offers(host.transfer(), &FileTransfer::incoming);
        QVERIFY(viewer.transfer()->offer(url));
        QTRY_VERIFY(!viewer.transfer()->busy());
        QCOMPARE(offers.size(), 0);
        const int atLock = captures.load();
        const auto prior = acks.size();
        viewer.sendInput({Input::KeyDown, 66});
        viewer.sendInput({Input::Down, 1, 14323, 765});
        QTRY_VERIFY_WITH_TIMEOUT(protectedFrames >= 2 && acks.size() > prior, 5600);
        QCOMPARE(captures.load(), atLock);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(viewer.state(), Session::Viewing);
        restored = true;
        event(bridge, WTS_SESSION_UNLOCK);
        QVERIFY(!host.desktopLocked());
        QTRY_VERIFY(newFrames >= 3);
        QVERIFY(!viewer.remoteLocked());
        QVERIFY(viewer.canSwitchDisplay());
        QCOMPARE(capability.count(), 2);
        viewer.sendInput({Input::KeyDown, 67});
        QTRY_COMPARE(sent.size(), 3);
        QCOMPARE(sent.last().code, 67);
        QCOMPARE(states.count(), established);
        event(bridge, WTS_CONSOLE_DISCONNECT);
        QCOMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(host.desktopLocked());
        event(bridge, WTS_CONSOLE_CONNECT);
        QVERIFY(!host.desktopLocked());
    }

    void windowsViewKeepsConnectionAndGrant_data() {
        QTest::addColumn<bool>("control");
        QTest::newRow("control") << true;
        QTest::newRow("view-only") << false;
    }

    void windowsViewKeepsConnectionAndGrant() {
        QFETCH(bool, control);
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(720, 30, 8, 2, false);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow hostWindow, viewerWindow;
        DesktopView local, view(viewerWindow.contentItem());
        QList<Input> sent;
        QList<QSize> atBoundary;
        int captures = 0;
        Bridge source(host, local, hostWindow, [&](QString &, bool, bool refresh) {
            if (!refresh) return QImage();
            QImage image(++captures == 1 ? QSize(640, 360) : QSize(480, 270), QImage::Format_RGB32);
            image.fill(Qt::cyan);
            return image;
        }, [&](const Input &in) { sent.append(in); return true; });
        // Exercise the actual Windows decoder, view and automatic frame ACKs.
        // Inject both adapters so neither window observes the real desktop.
        Bridge sink(viewer, view, viewerWindow, [](QString &, bool, bool) { return QImage(); },
                    [](const Input &) { return false; });
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(control);
        QTRY_COMPARE(view.frameSize(), QSize(640, 360));
        QTRY_VERIFY(!acks.isEmpty());
        const QPointer<QSslSocket> socket = viewer.findChild<QSslSocket *>();
        QVERIFY(socket && socket->isEncrypted() && lan::supportsDesktopLock(*socket));
        QSignalSpy disconnects(socket.data(), &QSslSocket::disconnected);
        QSignalSpy transitions(&viewer, &Session::stateChanged);
        connect(&viewer, &Session::remoteLockChanged, &view, [&] {
            atBoundary.append(view.frameSize());
        });

        event(source, WTS_SESSION_LOCK);
        QTRY_COMPARE(view.frameSize(), QSize(960, 540));
        QTRY_VERIFY(acks.size() >= 2);
        QVERIFY(viewer.remoteLocked());
        QCOMPARE(viewer.controlAllowed(), control);
        QVERIFY(!viewer.canSwitchDisplay());
        view.userInput({Input::Move, 0, 100, 200});

        const auto beforeUnlock = acks.size();
        event(source, WTS_SESSION_UNLOCK);
        QTRY_COMPARE(view.frameSize(), QSize(480, 270));
        QTRY_VERIFY(acks.size() > beforeUnlock);
        QVERIFY(!viewer.remoteLocked());
        QCOMPARE(viewer.controlAllowed(), control);
        QCOMPARE(viewer.canSwitchDisplay(), control);
        // Each notification must clear the old image synchronously.
        QCOMPARE(atBoundary, QList<QSize>({QSize(0, 0), QSize(0, 0)}));
        QVERIFY(sent.isEmpty());
        view.userInput({Input::Move, 0, 300, 400});
        // A later frame ACK fences input on the same ordered connection,
        // including the negative assertion for the read-only grant.
        QTRY_VERIFY(host.canSendFrame());
        const auto prior = acks.size();
        QImage marker(320, 180, QImage::Format_RGB32);
        marker.fill(Qt::magenta);
        host.sendFrame(codec::encode(marker));
        QTRY_COMPARE(view.frameSize(), marker.size());
        QTRY_VERIFY(acks.size() > prior);
        QCOMPARE(sent.size(), control ? 1 : 0);
        if (control) QCOMPARE(sent.first().x, 300);
        QCOMPARE(view.window(), &viewerWindow);
        QVERIFY(socket && socket->isEncrypted() && disconnects.isEmpty());
        QVERIFY(transitions.isEmpty());
        QCOMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(host.state(), Session::Sharing);
    }

    void unlockWaitsForCurrentDesktopAck() {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(720, 30, 8, 2, false);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow window;
        DesktopView local;
        QList<Input> sent;
        int captures = 0;
        Bridge bridge(host, local, window, [&](QString &, bool, bool refresh) {
            // One frame per desktop, independent of how long the test thread takes.
            if (!refresh) return QImage();
            QImage image(++captures == 1 ? QSize(640, 360) : QSize(320, 180), QImage::Format_RGB32);
            image.fill(Qt::cyan);
            return image;
        }, [&](const Input &in) { sent.append(in); return true; });
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        QSignalSpy received(&host, &Session::inputReceived);
        const auto frameSize = [&](int i) {
            return codec::decode(frames.at(i).at(0).toByteArray()).size();
        };
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(frameSize(0), QSize(640, 360));

        // Leave both the previous desktop and the lock notice unacknowledged.
        event(bridge, WTS_SESSION_LOCK);
        QTRY_COMPARE(frames.size(), 2);
        QVERIFY(viewer.remoteLocked());
        QCOMPARE(frameSize(1), QSize(960, 540));
        event(bridge, WTS_SESSION_UNLOCK);
        QTRY_VERIFY(!viewer.remoteLocked());
        QCOMPARE(acks.size(), 0);

        viewer.frameDecoded(); // previous desktop
        QTRY_COMPARE(acks.size(), 1);
        QTRY_COMPARE(frames.size(), 3);
        QCOMPARE(frameSize(2), QSize(320, 180));
        viewer.sendInput({Input::KeyDown, 65});
        viewer.sendInput({Input::Move, 0, 100, 200});
        QTRY_COMPARE(received.size(), 2);
        QVERIFY(sent.isEmpty());

        viewer.frameDecoded(); // lock notice
        QTRY_COMPARE(acks.size(), 2);
        viewer.sendInput({Input::KeyDown, 66});
        viewer.sendInput({Input::Move, 0, 300, 400});
        QTRY_COMPARE(received.size(), 4);
        QVERIFY(sent.isEmpty());

        viewer.frameDecoded(); // first frame of the current desktop
        QTRY_COMPARE(acks.size(), 3);
        QVERIFY(sent.isEmpty());
        viewer.sendInput({Input::KeyDown, 67});
        viewer.sendInput({Input::Move, 0, 500, 600});
        QTRY_COMPARE(received.size(), 6);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.at(0).action, Input::KeyDown);
        QCOMPARE(sent.at(0).code, 67);
        QCOMPARE(sent.at(1).action, Input::Move);
        QCOMPARE(sent.at(1).x, 500);
        QCOMPARE(sent.at(1).y, 600);
    }
};

QTEST_MAIN(LockScreenTests)
#include "lockscreen_tests.moc"
