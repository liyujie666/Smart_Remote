#include "filetransfer.h"
#include <QtEndian>
#include <QtTest>

namespace {
constexpr int Chunk = 16 * 1024;
constexpr quint8 Offer = 1, Data = 3, Ack = 4, Digest = 5;

QByteArray request(const QByteArray &filename, quint64 size = 1)
{
    QByteArray data(17, '\0');
    data[0] = Offer;
    data[8] = 42;
    qToBigEndian(size, data.data() + 9);
    return data + filename;
}

QUrl source(const QTemporaryDir &dir, const QByteArray &data)
{
    QFile file(dir.filePath(QStringLiteral("测试内容.bin")));
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return {};
    return QUrl::fromLocalFile(file.fileName());
}

bool empty(const QTemporaryDir &dir)
{
    return QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty();
}

struct Peers {
    FileTransfer a, b;
    bool writable = true;
    Peers()
    {
        a.setTransport([this](const QByteArray &packet) { return b.receive(packet); },
                       [this] { return writable; });
        b.setTransport([this](const QByteArray &packet) { return a.receive(packet); },
                       [] { return true; });
        a.setActive(true);
        b.setActive(true);
    }
};
}

class FileTransferTests final : public QObject {
    Q_OBJECT
private slots:
    void consentAndBoundaries()
    {
        QTemporaryDir input, output;
        const auto file = source(input, "file");
        QVERIFY(file.isValid() && output.isValid());
        FileTransfer t;
        QVERIFY(!t.offer(file));
        QVERIFY(!t.receive(request("in.txt")));
        t.setPanelOpen(true);
        QVERIFY(!t.inputBlocked());
        t.setPickerOpen(true);
        QVERIFY(!t.pickerOpen());
        t.setActive(true);
        t.setPanelOpen(true);
        QVERIFY(t.inputBlocked());
        QVERIFY(!t.offer(QUrl("https://example.invalid/file")));
        QVERIFY(!t.offer(QUrl::fromLocalFile(input.path())));
        QVERIFY(!t.receive(QByteArray(8, '\0')));
        QVERIFY(!t.receive(QByteArray(9 + Chunk + 1, '\0')));
        QVERIFY(!t.receive(request("huge.bin", FileTransfer::MaxBytes + 1)));
        QVERIFY(!t.receive(request(QByteArray(256, 'a'))));
        for (const auto *name : {"", ".", "..", "C:/a", "\\server", "../x", "..\\x", "x:y",
                                 "a.", "a ", " x", "CON.txt", "nuL", "PRN .txt", "aux",
                                 "COM1", "lpt².a", "\xFF", "new\nname", "wrong\u202Egnp.exe"}) {
            QVERIFY2(!t.receive(request(name)), name);
        }
        QVERIFY(!t.busy());
        QVERIFY(t.receive(request("sample.txt", FileTransfer::MaxBytes)));
        QVERIFY(t.pending());
        QCOMPARE(t.total(), FileTransfer::MaxBytes);
        QVERIFY(!t.offer(file));
        auto data = request("x").first(9);
        data[0] = Data;
        QVERIFY(!t.receive(data + "x"));
        QVERIFY(!t.accept(QUrl("https://example.invalid/folder")));
        QVERIFY(empty(output));
        t.setPickerOpen(true);
        QVERIFY(t.pickerOpen());
        t.setActive(false);
        QVERIFY(!t.busy() && !t.inputBlocked() && !t.pickerOpen() && t.name().isEmpty());
        QVERIFY(!t.accept(QUrl::fromLocalFile(output.path())));
    }

    void roundTrip()
    {
        Peers peers;
        for (int size : {0, 1, Chunk, 14 * Chunk + 9}) {
            QTemporaryDir input, output;
            QByteArray data(size, Qt::Uninitialized);
            for (int i = 0; i < size; ++i) data[i] = char(i * 7);
            auto &sender = size % 2 ? peers.a : peers.b;
            auto &receiver = size % 2 ? peers.b : peers.a;
            const auto file = source(input, data);
            QVERIFY(sender.offer(file));
            QVERIFY(sender.busy() && receiver.pending());
            QVERIFY(empty(output));
            QCOMPARE(receiver.name(), QFileInfo(file.toLocalFile()).fileName());
            QCOMPARE(receiver.total(), size);
            QVERIFY(receiver.accept(QUrl::fromLocalFile(output.path())));
            QTRY_VERIFY_WITH_TIMEOUT(!sender.busy() && !receiver.busy(), 2500);
            QCOMPARE(sender.completed(), size);
            QCOMPARE(receiver.completed(), size);
            QVERIFY(receiver.status().contains("SHA-256"));
            QFile saved(output.filePath(receiver.name()));
            QVERIFY(saved.open(QIODevice::ReadOnly));
            QCOMPARE(saved.readAll(), data);
        }
    }

    void noOverwrite()
    {
        QTemporaryDir input, output;
        Peers peers;
        QVERIFY(peers.a.offer(source(input, "incoming")));
        QVERIFY(!peers.b.accept(QUrl::fromLocalFile(input.path())));
        QVERIFY(peers.b.pending());
        QVERIFY(peers.b.accept(QUrl::fromLocalFile(output.path())));
        // A local file created after approval must also be preserved.
        QVERIFY(source(output, "local").isValid());
        QTRY_VERIFY(!peers.a.busy() && !peers.b.busy());
        QVERIFY(!peers.b.status().contains("SHA-256"));
        QFile saved(output.filePath(peers.b.name()));
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), QByteArray("local"));
    }

    void digestMismatch()
    {
        QTemporaryDir input, output;
        Peers peers;
        peers.a.setTransport([&](QByteArray packet) {
            if (packet[0] == Digest) packet[9] ^= 1;
            return peers.b.receive(packet);
        }, [] { return true; });
        QVERIFY(peers.a.offer(source(input, "bytes")));
        QVERIFY(peers.b.accept(QUrl::fromLocalFile(output.path())));
        QTRY_VERIFY(!peers.a.busy() && !peers.b.busy());
        QVERIFY(peers.b.status().contains("校验失败"));
        QVERIFY(empty(output));
    }

    void simultaneousOffers()
    {
        QTemporaryDir dir;
        Peers peers;
        QList<QByteArray> ab, ba;
        peers.a.setTransport([&](const QByteArray &p) { ab << p; return true; }, {});
        peers.b.setTransport([&](const QByteArray &p) { ba << p; return true; }, {});
        const auto file = source(dir, "data");
        QVERIFY(peers.a.offer(file));
        QVERIFY(peers.b.offer(file));
        QVERIFY(peers.b.receive(ab.takeFirst()));
        QVERIFY(peers.a.receive(ba.takeFirst()));
        QCOMPARE(ab.size(), 1);
        QCOMPARE(ba.size(), 1);
        QVERIFY(peers.b.receive(ab.takeFirst()));
        QVERIFY(peers.a.receive(ba.takeFirst()));
        QVERIFY(!peers.a.busy() && !peers.b.busy());
    }

    void backpressureAndCleanup()
    {
        QTemporaryDir input, output;
        Peers peers;
        peers.writable = false;
        const auto file = source(input, QByteArray(Chunk * 30, 'x'));
        QVERIFY(peers.a.offer(file));
        peers.b.cancel();
        QVERIFY(!peers.a.busy() && !peers.b.busy());
        QList<QByteArray> acks;
        peers.b.setTransport([&](const QByteArray &packet) {
            if (packet[0] != Ack) return peers.a.receive(packet);
            acks << packet;
            return true;
        }, {});
        QVERIFY(peers.a.offer(file));
        QVERIFY(peers.b.accept(QUrl::fromLocalFile(output.path())));
        QTest::qWait(60);
        QCOMPARE(peers.b.completed(), 0);
        peers.writable = true;
        QTRY_COMPARE(acks.size(), 8);
        QTest::qWait(60);
        QCOMPARE(acks.size(), 8);
        QCOMPARE(peers.a.completed(), 0);
        QCOMPARE(peers.b.completed(), 8 * Chunk);
        QVERIFY(!peers.a.receive(acks.last())); // Cannot acknowledge unsent or skipped chunks.
        QVERIFY(peers.a.receive(acks.takeFirst()));
        QTRY_COMPARE(acks.size(), 8);
        peers.a.cancel();
        QVERIFY(!peers.b.busy());
        for (const auto &packet : std::as_const(acks))
            QVERIFY(peers.a.receive(packet)); // In flight when canceled.
        QVERIFY(empty(output));
        QVERIFY(peers.a.offer(file));
        QVERIFY(peers.b.accept(QUrl::fromLocalFile(output.path())));
        QTRY_VERIFY(peers.b.completed() > 0);
        peers.b.setActive(false);
        QVERIFY(!peers.b.busy());
        QVERIFY(empty(output));
    }
};

QTEST_GUILESS_MAIN(FileTransferTests)
#include "filetransfer_tests.moc"
