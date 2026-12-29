#include "punch.h"
#include "lan.h"
#include "relayprotocol.h"
#include "../transport/lan/punch_recovery.h"
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QScopeGuard>
#include <QUdpSocket>
#include <QtTest>

namespace {
const QHostAddress loop(QHostAddress::LocalHost);

// Two simulated NAT mappings. The server sees the outside ports, and each
// client sees its peer's outside port as the source of peer-to-peer traffic.
class TestNetwork final : public QObject {
    QUdpSocket outside[2];
    quint16 client[2]{}, server = 0;
    QByteArray delayed;
public:
    int data = 0, acks = 0, prefixes = 0;
    bool legacy = false;
    quint16 port(int side) const { return outside[side].localPort(); }
    bool setup(quint16 port)
    {
        server = port;
        for (int i = 0; i < 2; ++i) {
            outside[i].setProxy(QNetworkProxy::NoProxy);
            if (!outside[i].bind(loop, 0)) return false;
            outside[i].setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 1024 * 1024);
            connect(&outside[i], &QUdpSocket::readyRead, this, [this, i] { read(i); });
        }
        return true;
    }
    void read(int i)
    {
        while (outside[i].hasPendingDatagrams()) {
            const auto packet = outside[i].receiveDatagram();
            const int from = packet.senderPort();
            auto bytes = packet.data();
            if (from == server) {
                outside[i].writeDatagram(bytes, loop, client[i]);
            } else if (from == client[1 - i]) {
                auto forward = [&](const QByteArray &payload) {
                    outside[1 - i].writeDatagram(payload, loop, client[i]);
                };
                if (bytes.at(21) == 'B' && legacy) continue;
                if (bytes.at(21) == 'C' && ++prefixes == 1) continue;
                if (bytes.at(21) == 'A' && ++acks == 1) continue;
                if (bytes.at(21) == 'D') {
                    switch (++data) {
                    case 1: continue; // drop
                    case 2: bytes[30] ^= 1; break; // bad HMAC
                    case 3: delayed = bytes; continue;
                    case 4: forward(bytes); forward(delayed); break; // reorder and duplicate
                    }
                }
                forward(bytes);
            } else {
                client[i] = quint16(from);
                outside[i].writeDatagram(bytes, loop, server);
            }
        }
    }
};
}

class PunchTests final : public QObject {
    Q_OBJECT
private slots:
    void recoveryTiming()
    {
        using sr::lan::net::Recovery;
        Recovery r;
        Recovery::Segment hole, ack;
        r.sent(hole, 0);
        for (int i = 1; i <= 3; ++i) {
            r.sent(ack, i);
            r.later(hole, ack, 80 + i);
            r.ack(ack, 80 + i);
        }
        QCOMPARE(r.interval(83), 4);
        QVERIFY(!r.retry(hole, 88, true)); // allow reordering
        const int initial = r.window();
        QVERIFY(r.retry(hole, 96, true));
        QVERIFY(r.window() < initial && r.window() > initial / 2);
        for (int i = 0; i < 3; ++i) r.later(hole, ack, 105);
        QVERIFY(!r.retry(hole, 146, true)); // old flight cannot prove retry loss
        QCOMPARE(r.interval(146), 20);
        for (int i = 0; i < 3; ++i) {
            r.sent(ack, 100 + i);
            r.later(hole, ack, 180 + i);
            r.ack(ack, 180 + i);
        }
        QVERIFY(r.retry(hole, 194, true));
        QCOMPARE(hole.first, 0); // retry never extends liveness
        r.sent(hole, 200);
        QVERIFY(!hole.retried() && !hole.laterAcks);
    }

    void deliveryRecovery()
    {
        using sr::lan::net::Recovery;
        Recovery cut;
        Recovery::Segment hole, ack;
        cut.sent(hole, 0);
        for (int i = 1; i <= 3; ++i) {
            cut.sent(ack, i);
            cut.later(hole, ack, 80 + i);
            cut.ack(ack, 80 + i);
        }
        QVERIFY(cut.retry(hole, 96, true));
        auto train = [](Recovery r, int bytes, int step, int start = 100, int delay = 80) {
            Recovery::Segment seg;
            for (int i = 0; i < 50; ++i) {
                r.sent(seg, start + i * step, bytes);
                r.ack(seg, start + i * step + delay);
            }
            return r;
        };
        const auto normal = train(cut, 100, 2);
        const auto bulk = train(cut, 1152, 2);
        QVERIFY(bulk.window() > normal.window());
        QCOMPARE(train(cut, 1152, 0).window(), normal.window()); // compressed ACKs
        QCOMPARE(train(cut, 1152, 11).window(), normal.window()); // sparse traffic
        QCOMPARE(train(bulk, 100, 2, 2000).window(), train(bulk, 100, 2, 2000, 300).window());
        QVERIFY(train(bulk, 100, 2, 300).window() > train(bulk, 100, 2, 2000).window());
        QVERIFY(train(bulk, 100, 2, 300, 300).window() < train(bulk, 100, 2, 300).window());
    }

    void recoveryBlackout()
    {
        using sr::lan::net::Recovery;
        Recovery r;
        Recovery::Segment first, second;
        r.sent(first, 0);
        r.sent(second, 1);
        int probes = 0;
        for (int now = 20; now <= 3000; now += 20) {
            probes += r.retry(first, now, true);
            QVERIFY(!r.retry(second, now, false));
        }
        QVERIFY(probes > 1 && probes <= 25);
        QCOMPARE(r.window(), 1);
        r.resumed(3010);
        r.ack(first, 3010);
        QVERIFY(r.window() > 1);
        QVERIFY(r.retry(second, 3020, true));
        QCOMPARE(second.first, 1);
    }

    void highLatencyStep()
    {
        using sr::lan::net::Recovery;
        for (int delay : {450, 650}) {
            Recovery r;
            Recovery::Segment s;
            for (int i = 0; i < 10; ++i) {
                r.sent(s, i * 100);
                r.ack(s, i * 100 + 80);
            }
            for (int i = 0; i < 6; ++i) {
                const int start = 1000 + i * (delay + 10);
                r.sent(s, start);
                for (int t = 20; t < delay; t += 20) r.retry(s, start + t, true);
                QCOMPARE(s.retried(), i == 0);
                r.ack(s, start + delay);
            }
        }
    }

    void lostPostBlackoutProbe()
    {
        using sr::lan::net::Recovery;
        Recovery r;
        Recovery::Segment s;
        r.sent(s, 0);
        QVERIFY(r.retry(s, 200, true));
        r.ack(s, 3000);
        r.sent(s, 3010);
        QVERIFY(!r.retry(s, 3500, true)); // one clean measurement opportunity
        QVERIFY(r.retry(s, 4010, true));
        QVERIFY(r.retry(s, 4210, true)); // retries don't restart the grace period
    }

    void endToEndTls_data()
    {
        QTest::addColumn<bool>("hostControl");
        QTest::addColumn<bool>("viewerControl");
        QTest::addColumn<bool>("hostVideo");
        QTest::addColumn<bool>("viewerVideo");
        QTest::addColumn<bool>("disabled");
        QTest::addColumn<bool>("hostHevc");
        QTest::addColumn<bool>("viewerHevc");
        QTest::newRow("both") << true << true << true << true << false << true << true;
        QTest::newRow("old-video-host") << true << true << true << true << false << false << true;
        QTest::newRow("old-video-viewer") << true << true << true << true << false << true << false;
        QTest::newRow("control-host") << true << true << false << true << false << false << true;
        QTest::newRow("control-viewer") << true << true << true << false << false << true << false;
        QTest::newRow("control-only") << true << true << false << false << false << true << true;
        QTest::newRow("disabled") << true << true << true << true << true << true << true;
        // A video preference cannot enable an extension outside desktop P2P.
        QTest::newRow("old-host") << false << true << true << true << false << false << true;
        QTest::newRow("old-viewer") << true << false << true << true << false << true << false;
        QTest::newRow("legacy") << false << false << true << true << false << false << false;
    }

    void endToEndTls()
    {
        QFETCH(bool, hostControl);
        QFETCH(bool, viewerControl);
        QFETCH(bool, hostVideo);
        QFETCH(bool, viewerVideo);
        QFETCH(bool, disabled);
        QFETCH(bool, hostHevc);
        QFETCH(bool, viewerHevc);
        const auto previous = qgetenv("SR_VIDEO_DISABLE_CHANNEL");
        const auto restore = qScopeGuard([previous] {
            if (previous.isNull()) qunsetenv("SR_VIDEO_DISABLE_CHANNEL");
            else qputenv("SR_VIDEO_DISABLE_CHANNEL", previous);
        });
        QVERIFY(qputenv("SR_VIDEO_DISABLE_CHANNEL", disabled ? "1" : "0"));
        QVERIFY(lan::initTls());
        PunchServer server;
        QVERIFY(server.bind(loop, 0));
        const auto secret = relay::nonce();
        const auto desktopKey = lan::normalizeCode(lan::newCode());
        server.allow(secret);
        Punch host, viewer;
        QSslSocket *a = nullptr, *b = nullptr;
        connect(&host, &Punch::ready, this, [&](QSslSocket *s) {
            a = s;
            QVERIFY(lan::configure(a, desktopKey, true, hostControl, hostVideo, hostHevc));
            a->startServerEncryption();
        });
        connect(&viewer, &Punch::ready, this, [&](QSslSocket *s) {
            b = s;
            QVERIFY(lan::configure(b, desktopKey, false, viewerControl, viewerVideo, viewerHevc));
            b->startClientEncryption();
        });
        host.start(loop, server.port(), secret, true);
        viewer.start(loop, server.port(), secret, false);
        QTRY_VERIFY_WITH_TIMEOUT(a && b && lan::verified(*a) && lan::verified(*b), 5000);
        for (auto *socket : {a, b}) {
            QCOMPARE(lan::supportsHevc(*socket), hostHevc && viewerHevc);
            QCOMPARE(lan::supportsControlChannel(*socket), hostControl && viewerControl);
            QCOMPARE(lan::supportsVideoChannel(*socket),
                     hostControl && viewerControl && hostVideo && viewerVideo && !disabled);
            QVERIFY(lan::supportsDesktopLock(*socket) && lan::supportsPeerUpdate(*socket));
            QVERIFY(lan::supportsDesktopMode(*socket));
            QVERIFY(lan::supportsDisplayLimit(*socket) && !lan::supportsText(*socket));
        }
        QCOMPARE(a->write("encrypted"), 9);
        a->disconnectFromHost(); // last TLS record can contain an explicit rejection
        QTRY_COMPARE(b->bytesAvailable(), 9);
        QCOMPARE(b->readAll(), QByteArray("encrypted"));
    }

    void stream_data()
    {
        QTest::addColumn<bool>("impaired");
        QTest::addColumn<bool>("legacy");
        QTest::newRow("direct") << false << false;
        QTest::newRow("loss-corruption-duplicate-reordering") << true << false;
        QTest::newRow("legacy-acks") << true << true;
    }
    void stream()
    {
        QFETCH(bool, impaired);
        QFETCH(bool, legacy);
        PunchServer server;
        QVERIFY(server.bind(loop, 0));
        TestNetwork network;
        network.legacy = legacy;
        if (impaired) QVERIFY(network.setup(server.port()));
        const auto secret = relay::nonce();
        server.allow(secret);
        Punch host, viewer;
        QSignalSpy lost(&host, &Punch::failed);
        QSslSocket *a = nullptr, *b = nullptr;
        connect(&host, &Punch::ready, this, [&](QSslSocket *s) { a = s; });
        connect(&viewer, &Punch::ready, this, [&](QSslSocket *s) { b = s; });
        host.start(loop, impaired ? network.port(0) : server.port(), secret, true);
        viewer.start(loop, impaired ? network.port(1) : server.port(), secret, false);
        QTRY_VERIFY_WITH_TIMEOUT(a && b, 5000);
        server.remove(secret); // session no longer depends on rendezvous
        QByteArray bytes(2 * 1024 * 1024 + 311, Qt::Uninitialized);
        for (int i = 0; i < bytes.size(); ++i) bytes[i] = char((i * 13 + i / 117) & 255);
        QCOMPARE(a->write(bytes), bytes.size());
        QTRY_COMPARE_WITH_TIMEOUT(b->bytesAvailable(), bytes.size(), 8000);
        QCOMPARE(b->readAll(), bytes);
        if (impaired) {
            QVERIFY(network.data > 4 && network.acks > 1);
            QCOMPARE(network.prefixes > 0, !legacy);
        }
        QCOMPARE(b->write("reverse"), 7);
        QTRY_COMPARE(a->bytesAvailable(), 7);
        QCOMPARE(a->readAll(), QByteArray("reverse"));
        QCOMPARE(lost.size(), 0);
        b->abort();
        QTRY_COMPARE(lost.size(), 1);
    }

    void revokedPermit()
    {
        PunchServer server;
        QVERIFY(server.bind(loop, 0));
        const auto secret = relay::nonce();
        server.allow(secret);
        server.remove(secret);
        Punch host, viewer;
        QSignalSpy ready(&host, &Punch::ready);
        QSignalSpy failed(&host, &Punch::failed);
        host.start(loop, server.port(), secret, true);
        viewer.start(loop, server.port(), secret, false);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 5500);
        QCOMPARE(ready.size(), 0);
    }
};

QTEST_GUILESS_MAIN(PunchTests)
#include "punch_tests.moc"
