#include "codec.h"
#include "audio.h"
#include <cmath>
#include "directory.h"
#include "identity.h"
#include "punch.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include "session.h"
#include "video.h"

#include <QGuiApplication>
#include <QNetworkProxy>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>
#include <cstdio>

namespace {
using wire::Input;
const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
#ifdef M3_LAN
constexpr bool direct = true;
#else
constexpr bool direct = false;
#endif

template<typename... Args>
void trace(const char *format, Args... args)
{
    std::printf(format, args...);
    std::fflush(stdout);
}

struct Hub {
    QTemporaryDir tmp;
    Identity identity;
    RelayServer relay{QByteArray{}};
    PunchServer punch;
    Directory directory{relay, punch};
    const QString password = QString::fromLatin1(relay::nonce().toHex().left(18));
    const QString username = "m3test";

    bool start(quint16 port)
    {
        // No physical interface. The optional UDP listener is also loopback only.
        directory.registrationOpen = true;
        return tmp.isValid() && identity.open(tmp.filePath("identity.pem"))
            && relay.listen(QHostAddress::LocalHost, 0)
            && directory.setup(tmp.filePath("accounts.json"), identity.certificate, identity.key)
            && directory.listen(QHostAddress::LocalHost, port)
            && (!qEnvironmentVariableIsSet("SR_M4_PUNCH") ||
                punch.bind(QHostAddress::LocalHost, directory.serverPort()));
    }

    QString server() const { return "127.0.0.1:" + QString::number(directory.serverPort()); }

    bool login(Session &session, bool create, bool otherAccount = false)
    {
        auto *a = session.account();
        a->login(server(), identity.pin(), otherAccount ? "m3guest" : username, password,
                 create ? "Win-M3" : "Viewer", create || otherAccount);
        return QTest::qWaitFor([&] { return a->online() && !a->devices().isEmpty(); }, 8000);
    }
};

// The fixture deliberately does not link remote_desktop or construct a Bridge.
// All pixels here are synthetic. No capture, audio device or OS input injection.
struct Screen : QObject {
    int sent = 0, ack = 0, inputs = 0, releases = 0, x = 32768, y = 32768, scroll = 0;
    QSet<int> keys, buttons;
    QElapsedTimer elapsed;
    codec::VideoEncoder encoder;

    explicit Screen(Session &host)
    {
#ifdef SR_TEST_TEXT
        connect(&host, &Session::textReceived, this, [this](const QString &text) {
            ++inputs;
            trace("TEXT utf16_units=%d\n", int(text.size()));
        });
#endif
        connect(&host, &Session::frameAcknowledged, this, [this] {
            ++ack;
            trace("ACK frame=%d delay_ms=%lld\n", ack, static_cast<long long>(elapsed.elapsed()));
        });
        connect(&host, &Session::inputReceived, this, [this](const Input &i) {
            ++inputs;
            trace("INPUT action=%d code=%d x=%d y=%d value=%d\n", i.action, i.code, i.x, i.y, i.value);
            switch (i.action) {
            case Input::Move: x = i.x; y = i.y; break;
            case Input::Down: buttons.insert(i.code); break;
            case Input::Up: buttons.remove(i.code); break;
            case Input::Wheel: scroll += i.value; break;
            case Input::KeyDown: keys.insert(i.code); break;
            case Input::KeyUp: keys.remove(i.code); break;
            }
        });
        connect(&host, &Session::releaseRequested, this, [this, &host] {
            if (host.state() == Session::Sharing) ++releases;
            trace("RELEASE source=%s held=%d\n", host.state() == Session::Sharing ? "viewer" : "cleanup",
                  int(keys.size() + buttons.size()));
            keys.clear();
            buttons.clear();
        });
    }

    bool submit(Session &host)
    {
        QImage image(960, 540, QImage::Format_RGB32);
        QPainter p(&image);
        p.fillRect(image.rect(), QColor("#112844"));
        p.setFont(QFont("Segoe UI", 19, QFont::DemiBold));
        const QColor colors[] = {QColor("#33dab4"), QColor("#f3c650"), QColor("#80afff"), QColor("#ff9075")};
        for (int i = 0; i < 4; ++i) {
            QRect rect(i % 2 ? 866 : 0, i >= 2 ? 446 : 0, 94, 94);
            p.fillRect(rect, colors[i]);
            p.setPen(QColor("#112844"));
            p.drawText(rect, Qt::AlignCenter, QString::number(i + 1));
        }
        p.setPen(QColor("#71d5ff"));
        p.drawText(170, 150, "SMART REMOTE   /   ACCOUNT TEST   " M3_VERSION);
        p.setPen(Qt::white);
        p.setFont(QFont("Segoe UI", 30, QFont::Bold));
        p.drawText(170, 230, QString("%1    %2").arg(host.viaRelay() ? "Relay" :
                                                       (host.routeLabel().startsWith("P2P") ? "P2P" : "LAN"),
                                                       sent ? "H.264" : "JPEG"));
        p.setFont(QFont("Consolas", 18));
        p.drawText(170, 300, QString("X %1   Y %2   Wheel %3").arg(x).arg(y).arg(scroll));
        p.drawText(170, 350, QString("Keys %1  Buttons %2  Frame %3").arg(keys.size()).arg(buttons.size()).arg(sent + 1));
        p.fillRect(170 + sent % 50 * 11, 390, 35, 6, QColor("#33dab4"));
        p.setBrush(buttons.isEmpty() ? Qt::white : Qt::yellow);
        p.drawEllipse(QPoint(x * 959 / 65535, y * 539 / 65535), 9, 9);
        p.end();
        const auto data = sent == 0 ? codec::encode(image) :
            encoder.encode(image, {720, 30, 4000, false, false, host.videoSettings().displayLimit});
        if (sent == 0 ? !data.startsWith("\xff\xd8") :
            (!data.startsWith(QByteArray::fromHex("000001")) && !data.startsWith(QByteArray::fromHex("00000001"))))
            return false;
        elapsed.start();
        ++sent;
        host.sendFrame(data);
        return true;
    }
};

#define REQUIRE(expr) do { if (!(expr)) { trace("FAIL line=%d check=%s\n", __LINE__, #expr); return 1; } } while (false)

int run(const QStringList &args)
{
    if (args.size() != 5) return 2;
    const auto decision = args[1];
    const bool reverse = decision == "reverse", revoke = decision == "revoke";
    const bool assistTest = args[4] == "assist-test";
    const bool self = args[4] == "self-test" || assistTest;
    const int rounds = std::max(revoke ? 2 : 1, args[2].toInt());
    if (self) qputenv("SR_M3_SELF_TEST", "1");
    else qunsetenv("SR_M3_SELF_TEST");
    REQUIRE(lan::initTls());
    Hub hub;
    REQUIRE(hub.start(args[3].toUShort()));
    Session host(direct ? loop : QList<lan::Endpoint>{}, wire::Port, hub.tmp.filePath("host.dat"));
    auto *a = host.account();
    const bool elevated = qEnvironmentVariableIntValue("SR_BG_ELEVATED") == 1;
    const bool expectPrompt = qEnvironmentVariableIntValue("SR_BG_EXPECT_PROMPT") == 1;
    const int delay = qEnvironmentVariableIntValue("SR_BG_DELAY_MS");
    const int after = qEnvironmentVariableIntValue("SR_BG_OBSERVE_MS");
    const int signalDrop = qEnvironmentVariableIntValue("SR_BG_DROP_MS");
    REQUIRE(!signalDrop || (!self && signalDrop > 0 && signalDrop < after));
    const int endAt = qEnvironmentVariableIntValue("SR_BG_END_AT_ACK");
    REQUIRE(delay >= 0 && delay < 30000 && after >= 0 && after <= 180000 && endAt >= 0);
    REQUIRE(!expectPrompt || elevated);
    host.setElevated(elevated); // Test state only. Never request OS elevation.
    REQUIRE(host.elevated() == elevated);
    // Exercise the actual thumbnail pipeline without reading the user's wallpaper.
    if (!self) {
        QImage wallpaper(640, 360, QImage::Format_RGB32);
        QPainter paint(&wallpaper);
        QLinearGradient sky(0, 0, 640, 360);
        sky.setColorAt(0, QColor("#263690"));
        sky.setColorAt(1, QColor("#00becc"));
        paint.fillRect(wallpaper.rect(), sky);
        paint.setPen(Qt::NoPen);
        paint.setBrush(QColor("#ffd36b"));
        paint.drawEllipse(QPoint(480, 125), 58, 58);
        paint.setBrush(QColor("#17578c"));
        paint.drawPolygon(QPolygon{{0,330},{230,125},{460,340},{640,230},{640,360},{0,360}});
        paint.end();
        const auto path = hub.tmp.filePath("sky.png");
        REQUIRE(wallpaper.save(path));
        a->wallpapers()->configure([path] { return path; });
    }
    const bool automatic = decision == "auto" || revoke;
    const bool requestedAudio = qEnvironmentVariableIsSet("SR_M4_AUDIO");
    const auto punchRounds = qEnvironmentVariableIntValue("SR_M4_PUNCH");
    a->setAllowSameAccountControl(automatic);
    REQUIRE(hub.login(host, true));
    REQUIRE(a->allowSameAccountControl() == automatic);
    trace("POLICY elevated=%d same_account=%d\n", int(elevated), int(automatic));

    QElapsedTimer monitor;
    monitor.start();
    int peers = 0, lost = 0;
    QString deviceId;
    bool changedIdentity = false;
    QObject monitorScope;
    auto snapshot = [&] {
        int online = 0;
        for (const auto &item : a->devices()) {
            const auto device = item.toMap();
            const auto id = device["id"].toString();
            if (id == a->id() || !device["online"].toBool()) continue;
            ++online;
            if (deviceId.isEmpty()) deviceId = id;
            if (deviceId != id) changedIdentity = true;
        }
        if (peers == online) return;
        if (online < peers) ++lost;
        peers = online;
        trace("PRESENCE ms=%lld peers=%d lost=%d\n", static_cast<long long>(monitor.elapsed()), peers, lost);
    };
    QObject::connect(a, &Account::changed, &monitorScope, snapshot);
    auto observe = [&] {
        if (!after) return true;
        int redials = 0;
        QObject scope;
        QObject::connect(&host, &Session::stateChanged, &scope, [&] {
            if (host.state() == Session::Connecting) ++redials;
        });
        const int prior = lost;
        if (signalDrop) {
            QTest::qWait(signalDrop);
            if (decision == "interrupt" && (host.state() != Session::Authorizing
                    || host.controlAllowed() || host.audioAllowed() || host.canSendFrame())) return false;
            // Exactly two loopback signalling sockets in this temporary Hub.
            // Keep the Windows socket intact and close only the test phone's.
            const auto channels = hub.directory.findChildren<QSslSocket *>(QString(), Qt::FindDirectChildrenOnly);
            const auto *own = a->findChild<QSslSocket *>(QString(), Qt::FindDirectChildrenOnly);
            if (!own || channels.size() != 2 || peers != 1) return false;
            QSslSocket *phone = nullptr;
            for (auto *s : channels) {
                if (!s->peerAddress().isLoopback() || !s->isEncrypted()) return false;
                if (s->peerPort() == own->localPort()) continue;
                if (phone) return false;
                phone = s;
            }
            if (!phone) return false;
            trace("SIGNAL_DROP after_ms=%d\n", signalDrop);
            phone->abort();
        }
        QTest::qWait(after - signalDrop);
        snapshot();
        trace("OBSERVED after_ms=%d peers=%d lost=%d redials=%d changed_id=%d\n",
              after, peers, lost, redials, int(changedIdentity));
        return host.state() == Session::Idle && a->online() && peers == 1 && !redials && !changedIdentity
            && !prior && lost == int(signalDrop > 0);
    };
    a->setAssistance(true);
    REQUIRE(QTest::qWaitFor([&] { return a->verificationCode().size() == 6; }, 5000));
    trace("VERSION=%s\nDECISION=%s\nROUTE=%s\nSERVER=10.0.2.2:%d\nPIN=%s\nUSER=%s\nPASSWORD=%s\n"
          "NUMBER=%s\nCODE=%s\nREADY\n", M3_VERSION, qPrintable(decision), direct ? "lan" : punchRounds ? "p2p" : "relay",
          hub.directory.serverPort(), qPrintable(hub.identity.pin()), qPrintable(hub.username),
          qPrintable(hub.password), qPrintable(a->deviceNumber()), qPrintable(a->verificationCode()));
    QObject::connect(a, &Account::assistanceChanged, &host, [a] {
        if (!a->verificationCode().isEmpty()) trace("CODE=%s\n", qPrintable(a->verificationCode()));
    });
    QObject::connect(&host, &Session::routeChanged, &host, [&host] {
        if (host.state() == Session::Connecting) trace("CONNECTING=%s\n", qUtf8Printable(host.routeLabel()));
    });
    QObject::connect(&host, &Session::noticeChanged, &host, [&host] {
        if (!host.notice().isEmpty()) trace("NOTICE=%s\n", qUtf8Printable(host.notice()));
    });

    std::unique_ptr<Session> viewer;
    codec::VideoDecoder decoder;
    bool decoded = true;
    if (self && !reverse) {
        viewer = std::make_unique<Session>(loop, wire::Port, hub.tmp.filePath("viewer.dat"));
        REQUIRE(hub.login(*viewer, false, assistTest));
        QObject::connect(viewer.get(), &Session::frameReceived, viewer.get(),
                         [&](const QByteArray &bytes) {
            decoded = !decoder.decode(bytes, false).isNull();
            if (decoded) viewer->frameDecoded();
            else viewer->stop();
        });
    }
    if (reverse) {
        // With an external Android client, only observe the real client's response.
        // Self-test mode instead emulates a viewer-only signal peer on loopback.
        QSslSocket phone;
        bool introduced = false;
        if (self) {
            phone.setPeerVerifyMode(QSslSocket::VerifyNone);
            phone.setProxy(QNetworkProxy::NoProxy);
            phone.setProtocol(QSsl::TlsV1_3);
            phone.connectToHostEncrypted("127.0.0.1", hub.directory.serverPort());
            REQUIRE(QTest::qWaitFor([&] { return phone.isEncrypted(); }, 5000));
            REQUIRE(phone.peerCertificate() == hub.identity.certificate);
            QObject::connect(&phone, &QSslSocket::readyRead, &phone, [&] {
                while (phone.canReadLine()) {
                    const auto msg = QJsonDocument::fromJson(phone.readLine()).object();
                    if (msg["op"] != "begin" || !msg["host"].toBool()) continue;
                    introduced = true;
                    const QJsonObject end{{"op", "end"}, {"sid", msg["sid"]}};
                    phone.write(QJsonDocument(end).toJson(QJsonDocument::Compact) + '\n');
                }
            });
            const auto random = [] { return QString::fromLatin1(relay::nonce().toHex()); };
            const QJsonObject login{{"op", "login"}, {"user", hub.username}, {"password", hub.password},
                {"create", false}, {"name", "Mobile"}, {"token", random()}, {"pub", random()},
                {"installation", random()}, {"platform", "android"}, {"canHost", false}};
            phone.write(QJsonDocument(login).toJson(QJsonDocument::Compact) + '\n');
        }
        QString target;
        bool legacy = false;
        REQUIRE(QTest::qWaitFor([&] {
            for (const auto &d : a->devices()) {
                const auto row = d.toMap();
                if (row["id"] != a->id() && row["online"].toBool()) {
                    target = row["id"].toString();
                    legacy = !row.contains("canHost");
                    trace("REVERSE platform=%s canHost=%d\n", qPrintable(row["platform"].toString()),
                          int(row["canHost"].toBool()));
                    return true;
                }
            }
            return false;
        }, self ? 8000 : 300000));
        a->call(target);
        REQUIRE(host.state() == Session::Connecting);
        REQUIRE(QTest::qWaitFor([&] { return host.state() != Session::Connecting; }, 10000));
        REQUIRE(host.state() == Session::Idle && !host.controlAllowed() && a->online());
        REQUIRE(!self || introduced == legacy);
        REQUIRE(legacy || !a->error().isEmpty());
        trace("REVERSE_ENDED legacy=%d error=%s\nPASS\n", int(legacy), qUtf8Printable(a->error()));
        return 0;
    }
    if (decision == "presence") {
        REQUIRE(!self && after && QTest::qWaitFor([&] { return peers == 1; }, 120000));
        REQUIRE(observe());
        trace("PASS\n");
        return 0;
    }
    for (int round = 1; round <= rounds; ++round) {
        Screen screen(host);
        if (assistTest) viewer->account()->assist(a->deviceNumber(), a->verificationCode());
        else if (viewer) viewer->account()->call(a->id());
        REQUIRE(QTest::qWaitFor([&] { return host.state() != Session::Idle; }, self ? 8000 : 300000));
        REQUIRE(QTest::qWaitFor([&] { return host.state() != Session::Connecting; }, 35000));
        const bool assist = a->assistanceSession();
        REQUIRE(!self || assist == assistTest);
        const bool expectedAuto = automatic && !assist && !(revoke && round > 1)
            && (!elevated || (!self && !expectPrompt));
        trace("CALL round=%d assist=%d auto=%d relay=%d\n", round, int(assist), int(host.autoGranted()),
              int(host.viaRelay()));
        const bool p2p = !direct && round <= punchRounds;
        REQUIRE((host.routeLabel().startsWith("P2P")) == p2p);
        REQUIRE(host.viaRelay() == (!direct && !p2p) && host.autoGranted() == expectedAuto);
        if (!expectedAuto) {
            REQUIRE(host.state() == Session::Authorizing);
            trace("AUTHORIZING\n");
            if (decision == "interrupt") {
                REQUIRE(signalDrop && signalDrop < 30000 && !delay);
                REQUIRE(observe());
                REQUIRE(!screen.inputs && !screen.sent && !screen.releases);
                trace("END decision=interrupt inputs=0 releases=0 frames=0\n");
                continue;
            }
            if (delay) {
                QTest::qWait(delay);
                snapshot();
                trace("DELAY ms=%d still_waiting=%d peers=%d inputs=%d releases=%d frames=%d\n",
                      delay, int(host.state() == Session::Authorizing), peers, screen.inputs, screen.releases, screen.sent);
                REQUIRE(host.state() == Session::Authorizing && !host.controlAllowed() && !host.audioAllowed()
                        && !host.canSendFrame() && !screen.inputs && !screen.releases && !screen.sent);
            }
            if (decision == "deny" || decision == "cancel" || (revoke && round > 1)) {
                if (decision == "cancel") {
                    if (viewer) viewer->stop();
                    REQUIRE(QTest::qWaitFor([&] { return host.state() == Session::Idle; }, 29000));
                } else host.reject();
                QTest::qWait(300);
                REQUIRE(host.state() == Session::Idle && !screen.inputs && !screen.sent);
                trace("END decision=%s\n", decision == "cancel" ? "cancel" : "deny");
                REQUIRE(observe());
                continue;
            }
            host.approve(decision != "view", requestedAudio);
        }
        REQUIRE(host.state() == Session::Sharing && host.controlAllowed() == (decision != "view"));
        REQUIRE(host.displayNegotiated() && (self || !host.canSwitchDisplay()));
        trace("SHARING control=%d\n", int(host.controlAllowed()));
        bool blackout = false;
        REQUIRE(host.audioAllowed() == (requestedAudio && !expectedAuto));
        QTimer sound;
        sound.setTimerType(Qt::PreciseTimer);
        int packets = 0;
        QObject::connect(&sound, &QTimer::timeout, &sound, [&] {
            if (!host.audioAllowed()) return;
            audio::PcmBlock pcm;
            for (int i = 0; i < audio::Frames; ++i)
                pcm[2 * i] = pcm[2 * i + 1] = qint16(800 * std::sin(2.0 * 3.141592654 * i / 96));
            host.sendAudio(audio::encode(pcm));
            if (++packets == qEnvironmentVariableIntValue("SR_M4_STOP")) {
                host.stopAudio();
                trace("AUDIO_STOPPED packets=%d\n", packets);
            }
        });
        if (host.audioAllowed()) sound.start(10);
        while (host.state() == Session::Sharing) {
            if (!blackout && p2p && screen.ack >= 5 && qEnvironmentVariableIsSet("SR_M4_RECOVERY")) {
                trace("UDP_OUTAGE\n");
                qputenv("SR_M4_UDP_OUTAGE", "1");
                blackout = true;
            }
            if (screen.ack >= 3 && revoke && round == 1) {
                REQUIRE(host.autoGranted());
                host.revokePeer();
                trace("REVOKED\n");
            } else if (endAt && screen.ack >= endAt) {
                host.stop();
                trace("HOST_STOP\n");
            } else if (viewer && screen.ack >= 3) viewer->stop();
            else if (screen.ack == screen.sent && host.canSendFrame()) REQUIRE(screen.submit(host));
            QTest::qWait(100);
        }
        sound.stop();
        trace("AUDIO packets=%d\n", packets);
        trace("END sent=%d acks=%d inputs=%d releases=%d\n",
              screen.sent, screen.ack, screen.inputs, screen.releases);
        REQUIRE(decoded && host.state() == Session::Idle && screen.keys.isEmpty() && screen.buttons.isEmpty());
        REQUIRE(screen.ack >= 2 && screen.ack <= screen.sent && screen.sent - screen.ack <= 1);
        REQUIRE(decision != "view" || (!screen.inputs && !screen.releases));
        if (viewer) REQUIRE(QTest::qWaitFor([&] { return viewer->state() == Session::Idle; }, 3000));
        QTest::qWait(300);
        REQUIRE(observe());
    }
    trace("PASS\n");
    return 0;
}
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", qgetenv("WINDIR") + "/Fonts");
    QGuiApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    return run(app.arguments());
}
