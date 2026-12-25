#include "punch.h"
#include "lan.h"
#include "relayprotocol.h"
#include <QNetworkDatagram>
#include <QNetworkProxy>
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
    int data = 0, acks = 0;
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
    void endToEndTls()
    {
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
            QVERIFY(lan::configure(a, desktopKey, true));
            a->startServerEncryption();
        });
        connect(&viewer, &Punch::ready, this, [&](QSslSocket *s) {
            b = s;
            QVERIFY(lan::configure(b, desktopKey, false));
            b->startClientEncryption();
        });
        host.start(loop, server.port(), secret, true);
        viewer.start(loop, server.port(), secret, false);
        QTRY_VERIFY_WITH_TIMEOUT(a && b && lan::verified(*a) && lan::verified(*b), 5000);
        QCOMPARE(a->write("encrypted"), 9);
        a->disconnectFromHost(); // last TLS record can contain an explicit rejection
        QTRY_COMPARE(b->bytesAvailable(), 9);
        QCOMPARE(b->readAll(), QByteArray("encrypted"));
    }

    void stream_data()
    {
        QTest::addColumn<bool>("impaired");
        QTest::newRow("direct") << false;
        QTest::newRow("loss-corruption-duplicate-reordering") << true;
    }
    void stream()
    {
        QFETCH(bool, impaired);
        PunchServer server;
        QVERIFY(server.bind(loop, 0));
        TestNetwork network;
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
        if (impaired) QVERIFY(network.data > 4 && network.acks > 1);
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
