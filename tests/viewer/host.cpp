#include "audio.h"
#include "codec.h"
#include "nativeinput.h"
#include "session.h"
#include "video.h"
#include <QGuiApplication>
#include <QPainter>
#include <QtTest>
#include <cstdio>

namespace {
using wire::Input;
const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
const QSize limit(640, 360);
const QString ip = QStringLiteral("127.0.0.1");

template<typename... Args>
void trace(const char *format, Args... args)
{
    std::printf(format, args...);
    std::fflush(stdout);
}

// All pixels are generated here. NativeInput's send function updates this
// in-memory model only. No system input, capture, clipboard or user profiles.
struct Desktop : QObject {
    int sent = 0, acks = 0, received = 0, releases = 0;
    int x = 32768, y = 32768, scroll = 0;
    QSet<int> keys, buttons;
    QElapsedTimer frameClock;
    NativeInput sink{[this](const Input &i) {
        switch (i.action) {
        case Input::Move: x = i.x; y = i.y; break;
        case Input::Down: buttons.insert(i.code); break;
        case Input::Up: buttons.remove(i.code); break;
        case Input::Wheel: scroll += i.value; break;
        case Input::KeyDown: keys.insert(i.code); break;
        case Input::KeyUp: keys.remove(i.code); break;
        }
        return true;
    }};

    explicit Desktop(Session &host)
    {
        connect(&host, &Session::inputReceived, this, [this](const Input &i) {
            ++received;
            trace("INPUT action=%d code=%d x=%d y=%d value=%d\n", i.action, i.code, i.x, i.y, i.value);
            QVERIFY(sink.apply(i));
        });
        connect(&host, &Session::releaseRequested, this, [this, &host] {
            if (host.state() == Session::Sharing) ++releases;
            sink.release();
            trace("RELEASE source=%s held=%d\n", host.state() == Session::Sharing ? "viewer" : "cleanup",
                  int(keys.size() + buttons.size()));
        });
        connect(&host, &Session::frameAcknowledged, this, [this] {
            ++acks;
            trace("ACK frame=%d delay_ms=%lld\n", acks, static_cast<long long>(frameClock.elapsed()));
        });
    }

    QImage draw(bool jpeg) const
    {
        QImage image(960, 540, QImage::Format_RGB32);
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(image.rect(), QColor("#112844"));
        p.setPen(QColor("#203c5b"));
        for (int i = 0; i < 960; i += 30) p.drawLine(i, 0, i, 540);
        for (int i = 0; i < 540; i += 30) p.drawLine(0, i, 960, i);
        p.setFont(QFont("Segoe UI", 18, QFont::DemiBold));
        const QColor colors[] = {QColor("#33dab4"), QColor("#f3c650"), QColor("#80afff"), QColor("#ff9075")};
        for (int i = 0; i < 4; ++i) {
            QRect rect(i % 2 ? 866 : 0, i >= 2 ? 446 : 0, 94, 94);
            p.fillRect(rect, colors[i]);
            p.setPen(QColor("#112844"));
            p.drawText(rect, Qt::AlignCenter, QString::number(i + 1));
        }
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#183655"));
        p.drawRoundedRect(QRect(145, 100, 670, 340), 22, 22);
        p.setPen(QColor("#71d5ff"));
        p.drawText(185, 160, "SMART REMOTE    /    LAN TEST    " SR_HOST_VERSION);
        p.setPen(Qt::white);
        p.setFont(QFont("Segoe UI", 32, QFont::Bold));
        p.drawText(185, 230, jpeg ? "JPEG" : "H.264");
        p.setFont(QFont("Consolas", 17));
        p.drawText(185, 300, QString("X %1   Y %2     Wheel %3").arg(x).arg(y).arg(scroll));
        p.drawText(185, 350, QString("Keys %1    Buttons %2     Frame %3").arg(keys.size()).arg(buttons.size()).arg(sent + 1));
        p.fillRect(185, 390, 580, 5, QColor("#284a73"));
        p.fillRect(185 + sent % 50 * 11, 390, 35, 5, QColor("#33dab4"));
        p.setBrush(buttons.isEmpty() ? Qt::white : Qt::yellow);
        p.setPen(QPen(Qt::black, 2));
        p.drawEllipse(QPoint(x * 959 / 65535, y * 539 / 65535), 9, 9);
        return image;
    }

    codec::VideoEncoder encoder;
    void submit(Session &host)
    {
        const bool jpeg = sent == 0;
        auto image = draw(jpeg);
        const auto packet = jpeg ? codec::encode(image) :
            encoder.encode(image, {720, 30, 4000, false, false, host.videoSettings().displayLimit});
        if (jpeg) QVERIFY(packet.startsWith("\xff\xd8"));
        else QVERIFY(packet.startsWith(QByteArray::fromHex("000001")) ||
                     packet.startsWith(QByteArray::fromHex("00000001")));
        QVERIFY(host.canSendFrame());
        frameClock.start();
        host.sendFrame(packet);
        ++sent;
    }
};
}

class HostTests final : public QObject {
    Q_OBJECT
public:
    QString probe, decision;

private slots:
    void initTestCase()
    {
        QVERIFY(lan::initTls());
        if (!probe.isEmpty()) QVERIFY(QFileInfo::exists(probe));
    }

    void android()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Session host(loop, wire::Port, dir.filePath("host.dat"));
        Desktop screen(host);
        host.host(ip);
        QCOMPARE(host.state(), Session::Listening);
        trace("HOST=%s DECISION=%s PORT=%d\nCODE=%s\n", SR_HOST_VERSION, qPrintable(decision),
              host.listeningPort(), qPrintable(host.code()));
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 300000);
        trace("AUTHORIZING\n");
        if (decision == "deny") {
            host.reject();
            QTest::qWait(250); // Flush the graceful TLS disconnect.
            QCOMPARE(host.state(), Session::Idle);
            return;
        }
        host.approve(decision == "control");
        QCOMPARE(host.state(), Session::Sharing);
        QVERIFY(host.displayNegotiated() && !host.canSwitchDisplay());
        // A stalled decoder cannot borrow a later access unit to produce its first frame.
        for (int i = 1; i <= 2; ++i) {
            QTRY_VERIFY(host.canSendFrame());
            screen.submit(host);
            QTRY_COMPARE_WITH_TIMEOUT(screen.acks, i, 11000);
        }
        QSize lastLimit;
        while (host.state() == Session::Sharing) {
            QTest::qWait(100);
            if (host.state() != Session::Sharing) break;
            const auto current = host.videoSettings().displayLimit;
            if (current != lastLimit) {
                lastLimit = current;
                trace("LIMIT width=%d height=%d\n", current.width(), current.height());
            }
            if (screen.acks == screen.sent && host.canSendFrame()) screen.submit(host);
            if (QTest::currentTestFailed()) return;
        }
        QCOMPARE(host.state(), Session::Idle);
        trace("END sent=%d acks=%d inputs=%d releases=%d\n", screen.sent, screen.acks, screen.received, screen.releases);
        QVERIFY(screen.keys.isEmpty() && screen.buttons.isEmpty());
        if (decision == "view") QVERIFY(!screen.received && !screen.releases);
        QVERIFY(screen.acks <= screen.sent && screen.sent - screen.acks <= 1);
    }

    void matrix_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto *name : {"deny", "cancel", "view", "view-audio", "control", "control-audio", "decode-fail"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void matrix()
    {
        QFETCH(QString, mode);
        const bool control = mode.startsWith("control");
        const bool sound = mode.endsWith("-audio");
        const bool sharing = mode != "deny" && mode != "cancel";
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Session host(loop, 0, dir.filePath("host.dat"));
        Desktop screen(host);
        QCOMPARE(host.peerUpdate()->localVersion(), QString(SR_HOST_VERSION));
        host.host(ip);
        QCOMPARE(host.state(), Session::Listening);

        QProcess child;
        QByteArray output;
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.setWorkingDirectory(dir.path());
        connect(&child, &QProcess::readyReadStandardOutput, &child, [&] { output += child.readAllStandardOutput(); });
        child.start(probe, {mode});
        QVERIFY(child.waitForStarted(5000));
        // Keep the per-run code out of process arguments and logs.
        auto config = "127.0.0.1:" + QByteArray::number(host.listeningPort()) + '\n' + host.code().toLatin1() + '\n';
        QCOMPARE(child.write(config), config.size());
        auto stopped = [&] { return child.state() == QProcess::NotRunning; };
        QTRY_VERIFY_WITH_TIMEOUT(output.contains("READY") || stopped(), 10000);
        QVERIFY2(!stopped(), output.constData());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!host.controlAllowed() && !host.audioAllowed() && !host.canSendFrame());
        if (mode == "deny") host.reject();
        if (mode == "cancel") QCOMPARE(child.write("CANCEL\n"), 7);

        if (sharing) {
            host.approve(control, sound);
            QCOMPARE(host.state(), Session::Sharing);
            QVERIFY(host.displayNegotiated() && !host.canSwitchDisplay());
            QCOMPARE(host.controlAllowed(), control);
            QCOMPARE(host.audioAllowed(), sound);
            host.sendAudio(audio::encode(audio::PcmBlock{}));
            QFile offer(dir.filePath("test.txt"));
            QVERIFY(offer.open(QIODevice::WriteOnly));
            QCOMPARE(offer.write("M2"), 2);
            offer.close();
            QVERIFY(host.transfer()->offer(QUrl::fromLocalFile(offer.fileName())));
            QTRY_VERIFY(host.canSendFrame());
            screen.submit(host);
            QTRY_VERIFY(output.contains("FIRST") || stopped());
            QVERIFY2(!stopped(), output.constData());
            QTRY_VERIFY(!host.transfer()->busy());
            QVERIFY(host.transfer()->status().contains("取消"));
            QTRY_COMPARE(host.videoSettings().displayLimit, limit);
            QTRY_COMPARE(screen.received, control ? 6 : 0);
            QCOMPARE(screen.acks, 0);
            QCOMPARE(screen.releases, 0);
            if (control) {
                QCOMPARE(screen.keys, QSet<int>{65});
                QCOMPARE(screen.buttons, QSet<int>{2});
                QCOMPARE(screen.x, 0);
                QCOMPARE(screen.y, 65535);
                QCOMPARE(screen.scroll, -120);
            }
            QCOMPARE(child.write("ACK1\n"), 5);
            if (mode != "decode-fail") {
                QTRY_COMPARE(screen.acks, 1);
                QTRY_COMPARE(screen.releases, control ? 1 : 0);
                QVERIFY(screen.keys.isEmpty() && screen.buttons.isEmpty());
                host.stopAudio();
                QTRY_VERIFY(host.canSendFrame());
                screen.submit(host);
                QTRY_VERIFY(output.contains("SECOND") || stopped());
                QVERIFY2(!stopped(), output.constData());
                QTRY_COMPARE(screen.received, control ? 11 : 0);
                if (control) QCOMPARE(screen.keys, QSet<int>{66});
                QCOMPARE(screen.acks, 1);
                QCOMPARE(child.write("ACK2\n"), 5);
                QTRY_COMPARE(screen.acks, 2);
                if (control) {
                    host.inputBlocked();
                    QTRY_VERIFY(output.contains("BLOCKED") || stopped());
                    QVERIFY2(!stopped(), output.constData());
                    QTRY_VERIFY(screen.releases >= 2);
                    QVERIFY(screen.keys.isEmpty());
                }
                QCOMPARE(child.write("DONE\n"), 5);
            }
        }
        QTRY_VERIFY_WITH_TIMEOUT(stopped(), 8000);
        output += child.readAllStandardOutput();
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(screen.acks, sharing && mode != "decode-fail" ? 2 : 0);
        QCOMPARE(screen.received, control ? 11 : 0);
        if (!control) QCOMPARE(screen.releases, 0);
        QVERIFY(screen.keys.isEmpty() && screen.buttons.isEmpty());
        QVERIFY(!host.controlAllowed() && !host.audioAllowed());
    }

    // Reuse both processes. Exercise the same Windows Session, but a fresh C
    // handle each round. Disconnect while holding a key and a button.
    void reconnect()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Session host(loop, 0, dir.filePath("host.dat"));
        QProcess child;
        QByteArray output;
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.setWorkingDirectory(dir.path());
        connect(&child, &QProcess::readyReadStandardOutput, &child, [&] { output += child.readAllStandardOutput(); });
        child.start(probe, {"repeat"});
        QVERIFY(child.waitForStarted(5000));
        auto stopped = [&] { return child.state() == QProcess::NotRunning; };
        for (int round = 1; round <= 20; ++round) {
            Desktop screen(host);
            host.host(ip);
            QCOMPARE(host.state(), Session::Listening);
            auto config = "127.0.0.1:" + QByteArray::number(host.listeningPort()) + '\n' + host.code().toLatin1() + '\n';
            QCOMPARE(child.write(config), config.size());
            QTRY_VERIFY(host.state() == Session::Authorizing || stopped());
            QVERIFY2(!stopped(), output.constData());
            QVERIFY(!host.controlAllowed() && !host.audioAllowed());
            host.approve(true);
            QTRY_VERIFY(host.canSendFrame());
            screen.submit(host);
            QTRY_VERIFY((screen.received == 2 && screen.acks == 1) || stopped());
            QVERIFY2(!stopped(), output.constData());
            QCOMPARE(screen.keys, QSet<int>{65});
            QCOMPARE(screen.buttons, QSet<int>{1});
            QCOMPARE(screen.releases, 0);
            QCOMPARE(child.write("STOP\n"), 5);
            QTRY_COMPARE(host.state(), Session::Idle);
            QCOMPARE(screen.releases, 1);
            QCOMPARE(screen.acks, 1);
            QCOMPARE(screen.received, 2);
            QVERIFY(screen.keys.isEmpty() && screen.buttons.isEmpty());
            QVERIFY(!host.controlAllowed() && !host.audioAllowed());
            trace("CYCLE %d\n", round);
        }
        QTRY_VERIFY(stopped());
        output += child.readAllStandardOutput();
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
    }
};

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", qgetenv("WINDIR") + "/Fonts");
    QGuiApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const auto args = app.arguments();
    if (args.size() != 3) return 2;
    HostTests tests;
    if (args[1] == "--probe") {
        tests.probe = QFileInfo(args[2]).absoluteFilePath();
        return QTest::qExec(&tests, QStringList{args.front(), "matrix", "reconnect"});
    }
    if (args[1] == "--android" && (args[2] == "deny" || args[2] == "view" || args[2] == "control")) {
        tests.decision = args[2];
        return QTest::qExec(&tests, QStringList{args.front(), "android"});
    }
    return 2;
}

#include "host.moc"
