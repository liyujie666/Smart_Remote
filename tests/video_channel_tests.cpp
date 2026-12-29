#include "videochannel.h"
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QUdpSocket>
#include <QtTest>

namespace {
using wire::Type;
const QHostAddress loop(QHostAddress::LocalHost);
constexpr int Rate = 24000, Pieces = 7;

// One parity group when enabled, with a short final piece. Test the complete
// byte stream rather than matching only the size of the reconstructed frame.
QByteArray picture(int seed)
{
    // Keep all seven pieces and the check in one initial pacing burst.
    QByteArray frame((Pieces - 1) * vfec::Payload + 1, Qt::Uninitialized);
    auto *data = frame.data();
    for (int i = 0; i < frame.size(); ++i) data[i] = char((i * 37 + i / 19 + seed) & 255);
    return frame;
}

// Two loopback NAT mappings. Only the SRP1 kind is inspected. The reliable
// signals are queued locally in order, standing in for the main TLS session.
class Pair final : public QObject {
    PunchServer server;
    QUdpSocket outside[2];
    quint16 client[2]{};
    Punch host, viewer;

    void forward(int side, const QByteArray &bytes)
    {
        if (outside[1 - side].writeDatagram(bytes, loop, client[side]) != bytes.size()) ok = false;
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
                if (bytes[21] == 'V') {
                    ++videos;
                    if (blackout) continue;
                    if (lose > 0) {
                        --lose;
                        continue;
                    }
                    if (hold) {
                        held.append(bytes);
                        if (held.size() == reverseAt) release(true);
                        continue;
                    }
                } else if (bytes[21] == 'W') ++requests;
                forward(side, bytes);
            } else {
                client[side] = quint16(from);
                outside[side].writeDatagram(bytes, loop, server.port());
            }
        }
    }

public:
    VideoChannel sender, receiver;
    QList<QByteArray> delivered, held, indexesHeld;
    bool holdIndex = false, autoAck = true;
    bool ok = true, blackout = false, hold = false, blockBackup = false;
    int ready = 0, videos = 0, requests = 0, seen = 0, indexes = 0, backups = 0;
    int lose = 0, reverseAt = 0;

    bool open()
    {
        if (!server.bind(loop, 0)) return false;
        for (int i : {0, 1}) {
            outside[i].setProxy(QNetworkProxy::NoProxy);
            if (!outside[i].bind(loop, 0, QAbstractSocket::DontShareAddress)) return false;
            connect(&outside[i], &QUdpSocket::readyRead, this, [this, i] { read(i); });
        }
        for (auto *endpoint : {&host, &viewer}) {
            connect(endpoint, &Punch::ready, this, [this] { ++ready; });
            connect(endpoint, &Punch::failed, this, [this] { ok = false; });
        }
        connect(&viewer, &Punch::videoDatagram, this, [this] { ++seen; });
        connect(&sender, &VideoChannel::reliable, this, [this](Type type, const QByteArray &payload) {
            if (type == Type::VideoIndex) {
                ++indexes;
                if (holdIndex) {
                    indexesHeld.append(payload);
                    return;
                }
            }
            if (type == Type::VideoBackup) {
                ++backups;
                if (blockBackup) return;
            }
            if (!receiver.receive(type, payload)) ok = false;
        }, Qt::QueuedConnection);
        connect(&receiver, &VideoChannel::reliable, this, [this](Type type, const QByteArray &payload) {
            if (!sender.receive(type, payload)) ok = false;
        }, Qt::QueuedConnection);
        connect(&receiver, &VideoChannel::frameReady, this, [this](const QByteArray &frame) {
            delivered.append(frame);
            if (autoAck) sender.ack();
        });
        const auto secret = VideoDatagram::newKey();
        server.allow(secret);
        host.start(loop, outside[0].localPort(), secret, true);
        viewer.start(loop, outside[1].localPort(), secret, false);
        return true;
    }

    bool start(bool mismatch = false)
    {
        const auto key = VideoDatagram::newKey();
        return sender.start(&host, true, key)
            && receiver.start(&viewer, false, mismatch ? VideoDatagram::newKey() : key);
    }

    void release(bool duplicate = false)
    {
        hold = false;
        while (!held.empty()) {
            const auto packet = held.takeLast();
            forward(1, packet); // V travels from host (0) to viewer (1).
            if (duplicate) forward(1, packet);
        }
    }
};
}

class VideoChannelTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qRegisterMetaType<wire::Type>("wire::Type");
    }

    void adaptiveParityAndRepair()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        const auto first = picture(1), second = picture(2), third = picture(3);
        p.lose = 1;
        QVERIFY(p.sender.sendFrame(first, Rate));
        QTRY_COMPARE(p.delivered.size(), 1);
        QCOMPARE(p.sender.stats().parity, 0);
        QVERIFY(p.requests > 0 && p.sender.stats().retransmits > 0);
        const auto repairs = p.sender.stats().retransmits;

        p.lose = 1;
        QVERIFY(p.sender.sendFrame(second, Rate));
        QTRY_COMPARE(p.delivered.size(), 2);
        QCOMPARE(p.sender.stats().parity, 1);
        QCOMPARE(p.receiver.stats().recovered, 1);
        QCOMPARE(p.sender.stats().retransmits, repairs);

        // Two holes in the same group require selective repair again.
        p.lose = 2;
        QVERIFY(p.sender.sendFrame(third, Rate));
        QTRY_COMPARE(p.delivered.size(), 3);
        QCOMPARE(p.sender.stats().parity, 2);
        const auto extra = p.sender.stats().retransmits - repairs;
        QVERIFY(extra > 0 && extra < Pieces);
        QCOMPARE(p.sender.stats().backups, 0);
        QCOMPARE(p.delivered, QList<QByteArray>({first, second, third}));
        QVERIFY(p.ok);
    }

    void reliablePayloadReleasedBeforeAck()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        p.autoAck = false;
        QByteArray large(1024 * 1024, 'J');
        QVERIFY(p.sender.sendFrame(large, Rate));
        QVERIFY(large.isDetached());
        QCOMPARE(p.sender.queuedBytes(), 0);
        QTRY_COMPARE(p.delivered.size(), 1);
        QCOMPARE(p.delivered.first(), large);
        QCOMPARE(p.backups, 1);
        QSignalSpy acks(&p.sender, &VideoChannel::acknowledged);
        QVERIFY(p.sender.receive(Type::FrameAck, {}));
        QCOMPARE(acks.count(), 1);
        QVERIFY(!p.sender.receive(Type::FrameAck, {}));
        QVERIFY(p.ok);
    }

    void reliableBackupAndContinue()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        const auto first = picture(4), second = picture(5);
        p.blackout = true;
        QVERIFY(p.sender.sendFrame(first, Rate));
        QTRY_COMPARE(p.delivered.size(), 1);
        QVERIFY(p.videos > 0 && p.backups > 0 && p.sender.stats().backups > 0);
        // Keep dropping V so the second picture must also be delivered reliably.
        QVERIFY(p.sender.sendFrame(second, Rate));
        QTRY_COMPARE(p.delivered.size(), 2);
        QCOMPARE(p.backups, 2);
        QCOMPARE(p.delivered, QList<QByteArray>({first, second}));
        QVERIFY(p.ok && p.sender.active() && p.receiver.active());
        p.blackout = false;
        QTest::qWait(2600);
        const auto direct = p.videos;
        QVERIFY(p.sender.sendFrame(picture(12), Rate));
        QTRY_COMPARE(p.delivered.size(), 3);
        QVERIFY(p.videos > direct);
        QCOMPARE(p.backups, 2);
    }

    void reorderedAndDuplicated()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        const auto first = picture(6), second = picture(7), third = picture(8);
        p.hold = true;
        p.reverseAt = 2 * Pieces;
        QVERIFY(p.sender.sendFrame(first, Rate));
        QVERIFY(p.sender.sendFrame(second, Rate));
        QTRY_VERIFY(!p.hold && p.seen >= 4 * Pieces);
        QTRY_COMPARE(p.delivered.size(), 2);
        QVERIFY(p.sender.sendFrame(third, Rate));
        QTRY_COMPARE(p.delivered.size(), 3);
        QCOMPARE(p.delivered, QList<QByteArray>({first, second, third}));
        QCOMPARE(p.backups, 0);
        QVERIFY(p.ok);
    }

    void wrongKey()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start(true));
        p.blockBackup = true; // A trusted full-frame backup would mask rejection.
        QVERIFY(p.sender.sendFrame(picture(9), Rate));
        QTRY_VERIFY(p.indexes && p.seen >= Pieces);
        QTRY_VERIFY(p.backups > 0);
        QVERIFY(p.ok && p.delivered.isEmpty());
    }

    void delayedIndexWithMissingPiece()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        QVERIFY(p.sender.sendFrame(picture(1), Rate));
        QTRY_COMPARE(p.delivered.size(), 1);
        p.holdIndex = true;
        p.lose = 1;
        QVERIFY(p.sender.sendFrame(picture(2), Rate));
        QTRY_COMPARE(p.delivered.size(), 2);
        QVERIFY(p.requests > 0 && p.sender.stats().retransmits > 0);
        QCOMPARE(p.delivered.last(), picture(2));
        QTRY_COMPARE(p.indexesHeld.size(), 1);
        QVERIFY(p.receiver.receive(Type::VideoIndex, p.indexesHeld.takeFirst()));
        QCOMPARE(p.delivered.size(), 2);
        QCOMPARE(p.backups, 0);
    }

    void delayedIndexAndAck()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        p.autoAck = false;
        QSignalSpy acks(&p.sender, &VideoChannel::acknowledged);
        // No picture may precede the very first reliable index.
        p.holdIndex = true;
        QVERIFY(p.sender.sendFrame(picture(1), Rate));
        QTRY_VERIFY(p.seen >= Pieces && p.indexesHeld.size() == 1);
        QVERIFY(p.delivered.isEmpty());
        QVERIFY(p.receiver.receive(Type::VideoIndex, p.indexesHeld.takeFirst()));
        QTRY_COMPARE(p.delivered.size(), 1);
        p.receiver.decoded();
        QTRY_COMPARE(acks.size(), 1);
        QVERIFY(p.sender.sendFrame(picture(2), Rate));
        QTRY_COMPARE(p.delivered.size(), 2); // same epoch bypasses delayed TLS
        QCOMPARE(p.delivered.last(), picture(2));
        p.receiver.decoded();
        QTRY_COMPARE(acks.size(), 2);
        QTRY_COMPARE(p.indexesHeld.size(), 1);
        QVERIFY(p.receiver.receive(Type::VideoIndex, p.indexesHeld.takeFirst()));
        QVERIFY(p.sender.receive(Type::FrameAck, {}));
        QVERIFY(p.sender.receive(Type::FrameAck, {}));
        QCOMPARE(acks.size(), 2); // late reliable ACKs never retire a later frame
        QCOMPARE(p.delivered.size(), 2);

        p.sender.fence(); // New desktop. The boundary is still in flight.
        const int seen = p.seen;
        QVERIFY(p.sender.sendFrame(picture(3), Rate));
        QTRY_VERIFY(p.seen >= seen + Pieces && p.indexesHeld.size() == 1);
        QCOMPARE(p.delivered.size(), 2);
        QCOMPARE(p.receiver.fence(), 0);
        QVERIFY(p.receiver.receive(Type::VideoIndex, p.indexesHeld.takeFirst()));
        QTRY_COMPARE(p.delivered.size(), 3);
        QVERIFY(p.sender.receive(Type::FrameAck, {}));
        p.receiver.decoded();
        QTRY_VERIFY(p.requests >= 3);
        QCOMPARE(acks.size(), 3);
        QVERIFY(!p.sender.receive(Type::FrameAck, {}));
        QVERIFY(p.ok);
    }

    void rejectedHevcRetiresOnTlsOnly()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        p.autoAck = false;
        QSignalSpy acks(&p.sender, &VideoChannel::acknowledged);
        QVERIFY(p.sender.sendFrame(picture(1), Rate));
        QTRY_COMPARE(p.delivered.size(), 1);
        p.receiver.decoded(false);
        QTest::qWait(60);
        QCOMPARE(acks.size(), 0);
        QVERIFY(p.sender.receive(Type::FrameAck, {}));
        QCOMPARE(acks.size(), 1);
        QVERIFY(p.sender.sendFrame(picture(2), Rate));
        QTRY_COMPARE(p.delivered.size(), 2);
        p.receiver.decoded();
        QTRY_COMPARE(acks.size(), 2);
        QVERIFY(p.sender.receive(Type::FrameAck, {}));
        QCOMPARE(acks.size(), 2);
    }

    void desktopFence()
    {
        Pair p;
        QVERIFY(p.open());
        QTRY_COMPARE(p.ready, 2);
        QVERIFY(p.start());
        p.hold = true;
        p.blockBackup = true;
        QVERIFY(p.sender.sendFrame(picture(10), Rate));
        QTRY_VERIFY(p.indexes == 1 && p.held.size() >= Pieces);
        p.sender.fence();
        QCOMPARE(p.receiver.fence(), 1);
        p.sender.ack();
        p.release();
        QTRY_VERIFY(p.seen >= Pieces);
        QVERIFY(p.delivered.isEmpty());
        p.blockBackup = false;
        const auto fresh = picture(11);
        QVERIFY(p.sender.sendFrame(fresh, Rate));
        QTRY_COMPARE(p.delivered.size(), 1);
        QCOMPARE(p.delivered.front(), fresh);
        QVERIFY(p.ok);
    }
};

QTEST_GUILESS_MAIN(VideoChannelTests)
#include "video_channel_tests.moc"
