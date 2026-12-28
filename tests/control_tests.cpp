#include "controlchannel.h"
#include "punch.h"
#include "relayprotocol.h"
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QUdpSocket>
#include <QtTest>

namespace {
using wire::Input;
using wire::Type;
const QHostAddress loop(QHostAddress::LocalHost);

// Two loopback NAT mappings. Only the SRP1 envelope is visible here.
// The primary ordered stream never progresses, even during control retries.
class Pair final : public QObject {
    PunchServer server;
    QUdpSocket outside[2];
    quint16 client[2]{};
    Punch host, viewer;
    QByteArray delayed, replay;
    int replaySide = 0;

    void forward(int side, const QByteArray &packet)
    {
        outside[1 - side].writeDatagram(packet, loop, client[side]);
    }

    void read(int side)
    {
        while (outside[side].hasPendingDatagrams()) {
            const auto packet = outside[side].receiveDatagram();
            const auto bytes = packet.data();
            const auto from = packet.senderPort();
            if (from == server.port()) {
                outside[side].writeDatagram(bytes, loop, client[side]);
            } else if (from == client[1 - side]) {
                if (bytes.size() < 22) continue;
                const auto kind = bytes[21];
                if (kind == 'D') {
                    ++dropped[side];
                    continue;
                }
                if (kind == 'I') {
                    ++inputs;
                    if (blackout) continue;
                    if (impaired) {
                        // Lose enough events to exhaust the five-event history.
                        // The following two packets cannot fill the first gap.
                        if (inputs <= 5) continue;
                        if (inputs == 6) {
                            delayed = bytes;
                            continue;
                        }
                        if (inputs == 7) {
                            replay = bytes;
                            replaySide = side;
                            forward(side, bytes);
                            forward(side, delayed);
                            // Fall through to duplicate the newer packet.
                        }
                    }
                } else if (kind == 'J') {
                    ++acks;
                    if (blackout || loseAcks || (impaired && acks == 1)) continue;
                }
                forward(side, bytes);
            } else {
                client[side] = quint16(from);
                outside[side].writeDatagram(bytes, loop, server.port());
            }
        }
    }

public:
    QSslSocket *a = nullptr, *b = nullptr;
    ControlChannel hc, vc;
    QList<QByteArray> delivered;
    bool impaired = false, blackout = false, loseAcks = false;
    int inputs = 0, acks = 0, dropped[2]{};

    bool open()
    {
        if (!server.bind(loop, 0)) return false;
        for (int i = 0; i < 2; ++i) {
            outside[i].setProxy(QNetworkProxy::NoProxy);
            if (!outside[i].bind(loop, 0)) return false;
            connect(&outside[i], &QUdpSocket::readyRead, this, [this, i] { read(i); });
        }
        connect(&host, &Punch::ready, this, [this](QSslSocket *s) { a = s; });
        connect(&viewer, &Punch::ready, this, [this](QSslSocket *s) { b = s; });
        connect(&hc, &ControlChannel::received, this, [this](const wire::Message &msg) {
            delivered.append(wire::pack(msg.type, msg.payload));
        });
        const auto secret = relay::nonce();
        server.allow(secret);
        host.start(loop, outside[0].localPort(), secret, true);
        viewer.start(loop, outside[1].localPort(), secret, false);
        return true;
    }

    bool start(bool mismatch = false)
    {
        // Stand in for the control key normally distributed by the primary TLS session.
        const auto key = ControlChannel::newKey();
        return hc.start(&host, true, key) &&
               vc.start(&viewer, false, mismatch ? ControlChannel::newKey() : key);
    }

    void replayInput() { forward(replaySide, replay); }

    void enableFallback()
    {
        // Simulate the two reliable TLS deliveries without re-entering send().
        connect(&vc, &ControlChannel::fallback, &hc, &ControlChannel::receiveFallback, Qt::QueuedConnection);
        connect(&hc, &ControlChannel::fallback, &vc, &ControlChannel::receiveFallback, Qt::QueuedConnection);
    }
};
}

class ControlTests final : public QObject {
    Q_OBJECT
private slots:
    void independentOrderedInput()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY_WITH_TIMEOUT(p.a && p.b, 5000);
        const QByteArray data(8192, 'x');
        QCOMPARE(p.a->write(data), data.size());
        QCOMPARE(p.b->write(data), data.size());
        QTRY_VERIFY(p.dropped[0] && p.dropped[1]);

        p.impaired = true;
        QVERIFY(p.start());
        QList<QByteArray> expected;
        const Input events[] = {{Input::Move, 0, 234, 567}, {Input::Down, 1, 234, 567},
            {Input::KeyDown, 65}, {Input::Move, 0, 345, 678}, {Input::KeyUp, 65},
            {Input::Up, 1, 345, 678}};
        for (const auto &event : events) {
            const auto bytes = event.encode();
            expected.append(wire::pack(Type::Input, bytes));
            QVERIFY(p.vc.send(Type::Input, bytes));
        }
        expected.append(wire::pack(Type::Release));
        QVERIFY(p.vc.send(Type::Release, {}));
        QTRY_COMPARE_WITH_TIMEOUT(p.vc.pending(), 0, 2000);
        QCOMPARE(p.delivered, expected);
        QVERIFY(p.inputs >= 9 && p.acks >= 2);

        // Replay an authenticated datagram after the old sequence has retired.
        // A new, distinct event proves that the receiver is still live.
        p.replayInput();
        const auto wheel = Input{Input::Wheel, 0, 789, 123, -120}.encode();
        expected.append(wire::pack(Type::Input, wheel));
        QVERIFY(p.vc.send(Type::Input, wheel));
        QTRY_COMPARE_WITH_TIMEOUT(p.vc.pending(), 0, 2000);
        QCOMPARE(p.delivered, expected);
        QCOMPARE(p.a->bytesAvailable(), 0);
        QCOMPARE(p.b->bytesAvailable(), 0);
    }

    void reliableFallback()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY_WITH_TIMEOUT(p.a && p.b, 5000);
        p.blackout = true;
        QVERIFY(p.start());
        QSignalSpy forward(&p.vc, &ControlChannel::fallback);
        QSignalSpy reverse(&p.hc, &ControlChannel::fallback);
        const auto move = Input{Input::Move, 0, 12, 34}.encode();
        QVERIFY(p.vc.send(Type::Input, move));
        QTRY_VERIFY_WITH_TIMEOUT(!forward.isEmpty(), 2000);
        QVERIFY(p.inputs > 0);
        const auto first = forward.first().first().toByteArray();
        QVERIFY(!first.isEmpty());
        auto damaged = first;
        damaged.back() ^= 1;
        p.hc.receiveFallback(damaged);
        QVERIFY(p.delivered.isEmpty());
        p.hc.receiveFallback(first);
        p.hc.receiveFallback(first);
        const QList<QByteArray> expected{wire::pack(Type::Input, move)};
        QCOMPARE(p.delivered, expected);
        QTRY_VERIFY_WITH_TIMEOUT(!reverse.isEmpty(), 2000);
        const auto ack = reverse.first().first().toByteArray();
        QVERIFY(!ack.isEmpty());
        damaged = ack;
        damaged.back() ^= 1;
        p.vc.receiveFallback(damaged);
        QCOMPARE(p.vc.pending(), 1);
        p.vc.receiveFallback(ack);
        QCOMPARE(p.vc.pending(), 0);

        // New key, same sequence space. Neither old input nor an old ACK
        // may apply to the first event of the next control epoch.
        p.hc.stop();
        p.vc.stop();
        QVERIFY(p.start());
        p.hc.receiveFallback(first);
        QCOMPARE(p.delivered, expected);
        p.enableFallback();
        QVERIFY(p.vc.send(Type::Release, {}));
        p.vc.receiveFallback(ack);
        QCOMPARE(p.vc.pending(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(p.vc.pending(), 0, 2000);
        QCOMPARE(p.delivered, expected + QList<QByteArray>{wire::pack(Type::Release)});
    }

    void lostAckAcrossPaths()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY_WITH_TIMEOUT(p.a && p.b, 5000);
        p.loseAcks = true;
        QVERIFY(p.start());
        p.enableFallback();
        QSignalSpy repaired(&p.hc, &ControlChannel::fallback);
        const auto wheel = Input{Input::Wheel, 0, 333, 444, 120}.encode();
        QVERIFY(p.vc.send(Type::Input, wheel));
        QTRY_COMPARE_WITH_TIMEOUT(p.vc.pending(), 0, 2000);
        QVERIFY(p.acks > 0 && !repaired.isEmpty());
        QCOMPARE(p.delivered, QList<QByteArray>{wire::pack(Type::Input, wheel)});
    }

    void staleFirstPress()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY(p.a && p.b);
        p.blackout = true;
        QVERIFY(p.start());
        QSignalSpy fallback(&p.vc, &ControlChannel::fallback);
        QSignalSpy expired(&p.hc, &ControlChannel::expired);
        QVERIFY(p.vc.send(Type::Input, Input{Input::KeyDown, 65}.encode()));
        QTRY_VERIFY(!fallback.isEmpty());
        const auto stale = fallback.first().first().toByteArray();
        QTest::qWait(1250);
        p.hc.receiveFallback(stale);
        QCOMPARE(expired.size(), 1);
        QVERIFY(p.delivered.isEmpty());
    }

    void wrongKey()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY_WITH_TIMEOUT(p.a && p.b, 5000);
        QVERIFY(p.start(true));
        QSignalSpy repair(&p.vc, &ControlChannel::fallback);
        QVERIFY(p.vc.send(Type::Input, Input{Input::KeyDown, 65}.encode()));
        QTRY_VERIFY_WITH_TIMEOUT(!repair.isEmpty(), 2000);
        QVERIFY(p.inputs > 0);
        p.hc.receiveFallback(repair.first().first().toByteArray());
        QVERIFY(p.delivered.isEmpty());
        QCOMPARE(p.vc.pending(), 1);
    }

    void mouseBurst()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY(p.a && p.b);
        QVERIFY(p.start());
        const auto move = [&](quint16 x) {
            return p.vc.send(Type::Input, Input{Input::Move, 0, x, 30}.encode());
        };
        const auto button = Input{Input::Down, 1, 100, 30}.encode();
        for (int i = 1; i <= 100; ++i) QVERIFY(move(i));
        QVERIFY(p.vc.send(Type::Input, button));
        for (int i = 101; i <= 200; ++i) QVERIFY(move(i));
        QVERIFY(p.vc.send(Type::Release));
        QTRY_COMPARE(p.vc.pending(), 0);
        const auto down = p.delivered.indexOf(wire::pack(Type::Input, button));
        QVERIFY(down > 0 && down + 2 < p.delivered.size());
        QCOMPARE(p.delivered[down - 1], wire::pack(Type::Input, Input(Input::Move, 0, 100, 30).encode()));
        QCOMPARE(p.delivered[p.delivered.size() - 2], wire::pack(Type::Input, Input(Input::Move, 0, 200, 30).encode()));
        QCOMPARE(p.delivered.last(), wire::pack(Type::Release));
        QVERIFY(p.delivered.size() < 20);
        QVERIFY(move(321));
        QTRY_COMPARE(p.vc.pending(), 0);
        QCOMPARE(p.delivered.last(), wire::pack(Type::Input, Input(Input::Move, 0, 321, 30).encode()));
    }

    void twoEnterKeys()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY(p.a && p.b);
        QVERIFY(p.start());
        QSignalSpy expired(&p.hc, &ControlChannel::expired);
        QVERIFY(p.vc.send(Type::Input, Input{Input::KeyDown, 13}.encode()));
        QVERIFY(p.vc.send(Type::Input, Input{Input::KeyDown, 13, 0, 0, 1}.encode()));
        QVERIFY(p.vc.send(Type::Input, Input{Input::KeyUp, 13, 0, 0, 1}.encode()));
        QTRY_COMPARE(p.delivered.size(), 3);
        QTRY_COMPARE(p.vc.pending(), 0);
        QTest::qWait(1350); // keepalives must renew the remaining main Enter
        QCOMPARE(expired.size(), 0);
        p.blackout = true;
        QTRY_COMPARE_WITH_TIMEOUT(expired.size(), 1, 3000);
    }

    void heldInputExpires_data()
    {
        QTest::addColumn<QByteArray>("held");
        QTest::newRow("mouse") << Input{Input::Down, 1, 123, 456}.encode();
        QTest::newRow("keyboard") << Input{Input::KeyDown, 65}.encode();
    }

    void heldInputExpires()
    {
        QFETCH(QByteArray, held);
        Pair p;
        QVERIFY(p.open());
        QTRY_VERIFY_WITH_TIMEOUT(p.a && p.b, 5000);
        QVERIFY(p.start());
        QSignalSpy expired(&p.hc, &ControlChannel::expired);
        QVERIFY(p.vc.send(Type::Input, held));
        QTRY_COMPARE(p.delivered.size(), 1);
        QCOMPARE(p.delivered.first(), wire::pack(Type::Input, held));
        QTRY_COMPARE(p.vc.pending(), 0);
        QCOMPARE(expired.size(), 0);
        // Drop the release on both paths. Only the host's lease can clear it.
        p.blackout = true;
        QVERIFY(p.vc.send(Type::Release, {}));
        QTRY_COMPARE_WITH_TIMEOUT(expired.size(), 1, 3000);
        QCOMPARE(p.delivered.size(), 1);
    }
};

QTEST_GUILESS_MAIN(ControlTests)
#include "control_tests.moc"
