#include "session.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QtEndian>
#include <QtTest>
#include <utility>

using wire::Type;
namespace {
const QList<lan::Endpoint> endpoints{{QHostAddress::LocalHost, 8}};
const QString loop = QStringLiteral("127.0.0.1");

struct Transfer {
    QByteArray epoch;
    QList<QByteArray> chunks;
    bool writable = true;
    ClipboardSync clipboard;

    Transfer()
    {
        clipboard.setTransport([this](Type type, QByteArrayView packet) {
            if (type == Type::ClipboardState) epoch = packet.toByteArray();
            else if (type == Type::ClipboardChunk) chunks.append(packet.toByteArray());
            else return false;
            return true;
        }, [this] { return writable; });
        clipboard.configure(true, true);
        clipboard.receive(Type::ClipboardState, epoch);
    }

    bool deliver(const QByteArray &chunk) { return clipboard.receive(Type::ClipboardChunk, chunk); }
    bool complete() const
    {
        if (chunks.isEmpty()) return false;
        const auto &last = chunks.last();
        return qFromBigEndian<quint32>(last.constData() + 9) + last.size() - sr::wire::ClipboardHeader
            == qFromBigEndian<quint32>(last.constData() + 5);
    }
};
}

class ClipboardTests final : public QObject {
    Q_OBJECT
    QClipboard *board = nullptr;
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        if (QGuiApplication::platformName() != "offscreen") QSKIP("Requires an isolated Qt clipboard");
        board = QGuiApplication::clipboard();
        QVERIFY(lan::initTls());
    }

    void consentAndSuspension()
    {
        Session host(endpoints, 0);
        host.setClipboardEnabled(true);
        host.host(loop);
        Session viewer(endpoints, host.listeningPort());
        viewer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!host.clipboardActive() && !viewer.clipboardActive());
        host.approve(true);
        QTRY_VERIFY(host.clipboardActive() && viewer.clipboardActive());
        host.setClipboardPaused(true);
        QVERIFY(!host.clipboardActive());
        QTRY_VERIFY(!viewer.clipboardActive());
        host.setClipboardPaused(false);
        QTRY_VERIFY(host.clipboardActive() && viewer.clipboardActive());
        viewer.setClipboardEnabled(false);
        QTRY_VERIFY(!host.clipboardActive() && !viewer.clipboardActive());
        viewer.setClipboardEnabled(true);
        QTRY_VERIFY(host.clipboardActive() && viewer.clipboardActive());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!host.clipboardActive() && !viewer.clipboardActive());

        host.host(loop);
        Session observer(endpoints, host.listeningPort());
        observer.join(loop, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        QTRY_COMPARE(observer.state(), Session::Viewing);
        QVERIFY(!host.clipboardActive() && !observer.clipboardActive());
    }

    void lockBoundary()
    {
        Listener listener;
        QSslSocket server;
        const auto code = lan::newCode();
        listener.accept = [&](qintptr fd) {
            QVERIFY(server.setSocketDescriptor(fd));
            QVERIFY(lan::configure(&server, lan::normalizeCode(code), true));
            server.startServerEncryption();
        };
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        Session viewer(endpoints, listener.serverPort());
        viewer.setClipboardEnabled(true);
        viewer.join(loop, code);
        QTRY_VERIFY(server.isEncrypted());
        QVERIFY(server.write(wire::pack(Type::Grant, QByteArray(1, 1)) +
                             wire::pack(Type::ClipboardState, "host")) > 0);
        QTRY_VERIFY(viewer.clipboardActive());
        QByteArray pending, epoch;
        bool shared = false;
        auto read = [&] {
            pending += server.readAll();
            wire::Message msg{};
            while (wire::take(pending, msg) == wire::Result::Ready) {
                if (msg.type == Type::ClipboardState) epoch = msg.payload;
                if (msg.type == Type::ClipboardChunk) shared = true;
            }
        };
        QTRY_VERIFY((read(), !epoch.isEmpty()));
        const auto old = epoch;
        QVERIFY(server.write(wire::pack(Type::DesktopLock, QByteArray(1, 1))) > 0);
        QTRY_VERIFY(viewer.remoteLocked() && !viewer.clipboardActive());
        board->setText("while locked");
        QVERIFY(server.write(wire::pack(Type::DesktopLock, QByteArray(1, 0))) > 0);
        QTRY_VERIFY(!viewer.remoteLocked() && viewer.clipboardActive());
        QTRY_VERIFY((read(), epoch != old && epoch != QByteArray(4, 0)));
        const auto body = QByteArray::fromHex("010000000300000000") + "new";
        QVERIFY(server.write(wire::pack(Type::ClipboardChunk, old + body)) > 0);
        QTest::qWait(60);
        QCOMPARE(board->text(), "while locked");
        QVERIFY(server.write(wire::pack(Type::ClipboardChunk, epoch + body)) > 0);
        QTRY_COMPARE(board->text(), "new");
        QTest::qWait(60);
        read();
        QVERIFY(!shared);
    }

    void bidirectionalTls()
    {
        Session host(endpoints, 0);
        host.setClipboardEnabled(true);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(viewer.isEncrypted());
        QVERIFY(lan::supportsClipboard(viewer));
        QByteArray pending, epoch, packet;
        auto read = [&] {
            pending += viewer.readAll();
            wire::Message msg{};
            while (wire::take(pending, msg) == wire::Result::Ready) {
                if (msg.type == Type::ClipboardState) epoch = msg.payload;
                if (msg.type == Type::ClipboardChunk) packet = msg.payload;
            }
        };
        QTRY_VERIFY((read(), !epoch.isEmpty()));
        QVERIFY(!host.clipboardActive());
        QVERIFY(viewer.write(wire::pack(Type::ClipboardState, "abcd")) > 0);
        QTRY_VERIFY(host.clipboardActive());
        board->setText("local");
        QTRY_VERIFY((read(), !packet.isEmpty()));
        QCOMPARE(packet.first(4), "abcd");
        QCOMPARE(packet.sliced(sr::wire::ClipboardHeader), "local");
        packet.replace(0, 4, epoch);
        packet.replace(sr::wire::ClipboardHeader, 5, "other");
        QVERIFY(viewer.write(wire::pack(Type::ClipboardChunk, packet)) > 0);
        packet.clear();
        QTRY_COMPARE(board->text(), "other");
        QTest::qWait(60);
        read();
        QVERIFY(packet.isEmpty());
        QCOMPARE(host.state(), Session::Sharing);
    }

    void legacyAndReadOnly_data()
    {
        QTest::addColumn<bool>("legacy");
        QTest::newRow("legacy") << true;
        QTest::newRow("view-only") << false;
    }

    void legacyAndReadOnly()
    {
        QFETCH(bool, legacy);
        Session host(endpoints, 0);
        host.host(loop);
        QSslSocket viewer;
        QVERIFY(lan::configure(&viewer, lan::normalizeCode(host.code()), false));
        if (legacy) {
            auto tls = viewer.sslConfiguration();
            tls.setAllowedNextProtocols({"smartremote-update/2"});
            viewer.setSslConfiguration(tls);
        }
        viewer.connectToHostEncrypted(loop, host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(legacy);
        QTRY_VERIFY(viewer.isEncrypted());
        QCOMPARE(lan::supportsClipboard(viewer), !legacy);
        QVERIFY(!host.clipboardActive());
        QVERIFY(viewer.write(wire::pack(Type::ClipboardState, "abcd")) > 0);
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void textAndExclusions()
    {
        board->setText("before grant");
        Transfer t;
        QVERIFY(t.clipboard.active());
        QTest::qWait(30);
        QVERIFY(t.chunks.isEmpty());
        ClipboardSync::copyPrivate("local invitation");
        QTest::qWait(30);
        QVERIFY(t.chunks.isEmpty());
        auto *files = new QMimeData;
        files->setUrls({QUrl::fromLocalFile("C:/example.txt")});
        files->setText("local file");
        board->setMimeData(files);
        QTest::qWait(30);
        QVERIFY(t.chunks.isEmpty());
        auto *hidden = new QMimeData;
        hidden->setData("application/x-qt-windows-mime;value=\"ExcludeClipboardContentFromMonitorProcessing\"", "1");
        hidden->setText("excluded");
        board->setMimeData(hidden);
        QTest::qWait(30);
        QVERIFY(t.chunks.isEmpty());
        const QString text = QStringLiteral("换行\n剪贴板 \U0001F680").repeated(4000);
        board->setText(text);
        QTRY_VERIFY(t.complete());
        QVERIFY(t.chunks.size() > 1);
        auto packets = std::exchange(t.chunks, {});
        for (const auto &packet : packets) QVERIFY(t.deliver(packet));
        QCOMPARE(board->text(), text);
        QTest::qWait(60);
        QVERIFY(t.chunks.isEmpty()); // no reflected transfer
        QSignalSpy warning(&t.clipboard, &ClipboardSync::warning);
        board->setText(QString(1024 * 1024 + 1, 'a'));
        QTRY_COMPARE(warning.size(), 1);
        QVERIFY(t.chunks.isEmpty());
    }

    void pngRoundTrip_data()
    {
        QTest::addColumn<bool>("opaque");
        QTest::newRow("screenshot") << true;
        QTest::newRow("alpha") << false;
    }

    void pngRoundTrip()
    {
        QFETCH(bool, opaque);
        Transfer t;
        QImage image(512, 256, opaque ? QImage::Format_RGB32 : QImage::Format_ARGB32);
        QRandomGenerator random(123);
        for (int row = 0; row < image.height(); ++row) {
            auto *line = reinterpret_cast<quint32 *>(image.scanLine(row));
            random.fillRange(line, image.width());
            if (opaque) for (int x = 0; x < image.width(); ++x) line[x] |= 0xff000000;
        }
        image.setText("Source", "private metadata");
        board->setImage(image);
        QTRY_VERIFY(t.complete());
        auto packets = std::exchange(t.chunks, {});
        QVERIFY(packets.size() > 2);
        QSignalSpy changes(board, &QClipboard::dataChanged);
        for (const auto &packet : packets) {
            QVERIFY(packet.size() <= sr::wire::MaxClipboardChunk);
            QVERIFY(t.deliver(packet));
        }
        QTRY_COMPARE(changes.size(), 1);
        QCOMPARE(board->image().convertToFormat(image.format()), image);
        QVERIFY(board->image().text("Source").isEmpty());
        QTest::qWait(60);
        QVERIFY(t.chunks.isEmpty());
    }

    void staleAndMalformed()
    {
        Transfer t;
        t.writable = false;
        board->setText("superseded");
        QTest::qWait(30);
        QVERIFY(t.chunks.isEmpty());
        board->setText("new");
        QTest::qWait(30);
        t.writable = true;
        QTRY_VERIFY(t.complete());
        QCOMPARE(t.chunks.size(), 1);
        const auto packet = t.chunks.first();
        QCOMPARE(packet.sliced(sr::wire::ClipboardHeader), "new");
        auto malformed = packet;
        malformed[4] = 7;
        QVERIFY(!t.deliver(malformed));
        malformed = packet;
        malformed[5] = 0x7f;
        QVERIFY(!t.deliver(malformed));
        malformed = packet;
        malformed[13] = char(0xff);
        QVERIFY(!t.deliver(malformed));
        t.clipboard.configure(true, false);
        board->setText("locked");
        QVERIFY(t.deliver(packet));
        t.clipboard.configure(true, true);
        QVERIFY(t.deliver(packet));
        QTest::qWait(30);
        QCOMPARE(board->text(), "locked");
        QCOMPARE(t.chunks.size(), 1);
    }
};

QTEST_MAIN(ClipboardTests)
#include "clipboard_tests.moc"
