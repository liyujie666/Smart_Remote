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
};

QTEST_MAIN(LockScreenTests)
#include "lockscreen_tests.moc"
