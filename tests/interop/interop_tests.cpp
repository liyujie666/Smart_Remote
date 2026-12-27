#include "audio.h"
#include "codec.h"
#include "directory.h"
#include "identity.h"
#include "punch.h"
#include "nativeinput.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include "session.h"
#include "../testhub.h"
#include <QtTest>
#include <cstdio>

namespace {
#ifdef SR_FROZEN_RELEASE
constexpr bool frozenRelease = true;
#else
constexpr bool frozenRelease = false;
#endif
const QString ip = QStringLiteral("127.0.0.1");
const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
const QString lanRoute = QStringLiteral("局域网直连");
const QString udpRoute = QStringLiteral("P2P 打洞直连");
const QString relayRoute = QStringLiteral("服务器中继");
const QSize limit(640, 480);
const QSize frameSize(320, 180);
const wire::Input pressed{wire::Input::Down, 1, 0, 65535};
const wire::Input held{wire::Input::KeyDown, 65};
const QByteArray barrier = "SR2-WAITING";

struct Hub {
    QTemporaryDir dir;
    Identity identity;
    RelayServer relay{QByteArray{}};
    PunchServer punch;
    Directory directory{relay, punch};
    const QString password = QString::fromLatin1(relay::nonce().toHex());

    bool start(bool udp = true)
    {
        directory.registrationOpen = directory.registrationLocalOnly = true;
        return dir.isValid() && identity.open(dir.filePath("identity.pem"))
            && relay.listen(QHostAddress::LocalHost, 0)
            && directory.setup(dir.filePath("accounts.json"), identity.certificate, identity.key)
            && (udp ? listenTestHub(directory, punch, QHostAddress::LocalHost)
                    : directory.listen(QHostAddress::LocalHost, 0));
    }

    void login(Session &host, bool create = true)
    {
        host.account()->login(ip + ":" + QString::number(directory.serverPort()), identity.pin(),
                              "lab", password, "host", create, false);
    }
};

QVariantMap peerDevice(Account *account)
{
    for (const auto &value : account->devices()) {
        const auto device = value.toMap();
        if (device["id"] != account->id()) return device;
    }
    return {};
}

bool online(Account *account, const QString &id)
{
    for (const auto &value : account->devices()) {
        const auto device = value.toMap();
        if (device["id"] == id && device["online"].toBool() && !device["busy"].toBool())
            return true;
    }
    return false;
}
}

// Each child is a separate executable linked against its own release's remote_core.
// Only per-run setup travels over stdin. Frames, grants, input and acknowledgements
// always go through the production Session and its negotiated TLS connection.
class Peer final : public QObject {
    Q_OBJECT
    QJsonObject setup;
    int port = 0;

private slots:
    void initTestCase()
    {
        QFile pipe;
        QVERIFY(pipe.open(stdin, QIODevice::ReadOnly));
        setup = QJsonDocument::fromJson(pipe.readLine(8192)).object();
        port = setup["port"].toInt();
        QVERIFY(port > 0 && port <= 65535);
        QVERIFY(lan::initTls());
    }

    void writeProfile()
    {
        // All paths are private to this case. Seed the store through the
        // writer release's API, never by editing its protected JSON.
        const auto file = QDir::current().filePath("host.dat");
        const auto other = QDir::current().filePath("viewer.dat");
        QVERIFY(!QFileInfo::exists(file) && !QFileInfo::exists(other));
        const auto pin = setup["pin"].toString();
        Session writer(loop, 0, file);
        QCOMPARE(writer.peerUpdate()->localVersion(), setup["writer"].toString());
        writer.account()->login(ip + ":" + QString::number(port), pin, "lab",
                                setup["password"].toString(), "host", true, true);
        QTRY_VERIFY(writer.account()->online());
        Profiles host(file), viewer(other);
        QVERIFY(host.select(pin, "lab") && viewer.select(pin, "lab"));
        QVERIFY(host.id() == writer.account()->id());
        QVERIFY(host.grant(viewer.id(), "viewer", viewer.publicKey(), false));
        if (setup["otherGrant"].toBool())
            QVERIFY(host.grant(QString(64, 'b'), "other", relay::nonce(), true));
        if (setup["revoked"].toBool()) QVERIFY(host.revoke(viewer.id(), false));
        QVERIFY(host.trusted(viewer.id(), viewer.publicKey()) != setup["revoked"].toBool());
        writer.account()->disconnectForRestart();
        QVERIFY(writer.account()->canResume());
    }

    void exchange()
    {
        const bool account = setup["account"].toBool();
        const bool assist = setup["assist"].toBool();
        const bool control = setup["control"].toBool();
        const bool audio = setup["sound"].toBool();
        const auto hostVersion = setup["hostVersion"].toString();
        Session viewer(loop, account ? 0 : port, QDir::current().filePath("viewer.dat"));
        QCOMPARE(viewer.peerUpdate()->localVersion(), setup["viewerVersion"].toString());
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy sound(&viewer, &Session::audioReceived);
        bool waiting = false, viewed = false;
        connect(&viewer, &Session::stateChanged, this, [&] {
            if (viewer.state() == Session::Waiting) {
                waiting = true;
                if (!setup["observeRevoke"].toBool()) {
                    viewer.sendInput({wire::Input::Move, 0, 11, 22});
                    viewer.releaseInput();
                }
                std::puts(barrier.constData());
                std::fflush(stdout);
            }
            if (viewer.state() == Session::Viewing) viewed = true;
        });

        if (account) {
            auto *a = viewer.account();
            const bool other = setup["otherUser"].toBool();
            a->login(ip + ":" + QString::number(port), setup["pin"].toString(),
                     other ? "other" : "lab", setup["password"].toString(), "viewer", other, false);
            QTRY_VERIFY(a->online());
            if (assist) {
                a->assist(setup["number"].toString(), setup["code"].toString());
            } else {
                const auto id = setup["id"].toString();
                QTRY_VERIFY(online(a, id));
                a->call(id);
            }
        } else {
            viewer.join(ip, setup["code"].toString());
        }

        QTRY_VERIFY_WITH_TIMEOUT(waiting, 18000);
        if (setup["observeRevoke"].toBool()) {
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QVERIFY(frames.isEmpty() && sound.isEmpty());
            return;
        }
        if (setup["deny"].toBool()) {
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QVERIFY(!viewed && !viewer.controlAllowed() && !viewer.audioAllowed());
            QVERIFY(frames.isEmpty() && sound.isEmpty());
            QVERIFY(viewer.notice().contains("拒绝"));
            return;
        }
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(viewer.accountSession(), account);
        QCOMPARE(viewer.account()->assistanceSession(), assist);
        QCOMPARE(viewer.routeLabel(), setup["route"].toString());
        QCOMPARE(viewer.controlAllowed(), control);
        QCOMPARE(viewer.audioAllowed(), audio);
        QVERIFY(viewer.displayNegotiated());
        QCOMPARE(viewer.canSwitchDisplay(), control);

        QTRY_COMPARE(frames.size(), 1);
        const auto jpeg = frames.first().first().toByteArray();
        QVERIFY(jpeg.startsWith("\xff\xd8"));
        QCOMPARE(codec::decode(jpeg).size(), frameSize);
        QCOMPARE(sound.size(), audio ? 1 : 0);
        if (audio) {
            audio::PcmBlock pcm{};
            QVERIFY(audio::decode(sound.first().first().toByteArray(), pcm));
        }
        auto *update = viewer.peerUpdate();
        QCOMPARE(update->version(), control ? hostVersion : QString());
        QCOMPARE(update->offered(), control && QVersionNumber::fromString(update->localVersion())
                                            > QVersionNumber::fromString(hostVersion));
        QVERIFY(!update->available()); // test peer has no installer

        // Also attempt these in view-only mode. The host must see no input
        // and no Release, but must still receive the subsequent FrameAck.
        viewer.sendInput(pressed);
        viewer.releaseInput();
        viewer.sendInput(held);
        viewer.requestDisplay(limit);
        viewer.frameDecoded();
        QTRY_COMPARE(frames.size(), 2);
        QVERIFY(!viewer.audioAllowed());
        const auto avc = frames.last().first().toByteArray();
        QVERIFY(avc.startsWith(QByteArray::fromHex("000001")) ||
                avc.startsWith(QByteArray::fromHex("00000001")));
        codec::VideoDecoder decoder;
        QCOMPARE(decoder.decode(avc, false).size(), frameSize);
        viewer.frameDecoded();
        if (setup["viewerStops"].toBool()) {
            // The host sends InputBlocked only after receiving both acks.
            QTRY_VERIFY(viewer.notice().contains("Windows"));
            viewer.stop(); // no final release for the held key
        }
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!viewer.controlAllowed() && !viewer.audioAllowed() && !viewer.displayNegotiated());
        QCOMPARE(frames.size(), 2);
    }
};

class InteropTests final : public QObject {
    Q_OBJECT
public:
    QString hostVersion, viewerVersion, viewerExe;

private:
    enum Decision { Deny, View, ViewAudio, Control, ControlAudio, GrantTrust, GrantAdmin, Trusted, Automatic, ObserveRevoke };
    enum End { HostStops, ViewerStops, Revoke };
    enum Kind { Manual, SameAccount, AssistOther, AssistSame };

    void exchange(Session &host, const QString &dir, Decision decision, End end, Kind kind,
                  const QString &route, Hub *hub = nullptr)
    {
        const bool account = kind != Manual;
        const bool assist = kind == AssistOther || kind == AssistSame;
        const bool observe = decision == ObserveRevoke;
        const bool control = !observe && decision != Deny && decision != View && decision != ViewAudio;
        const bool sound = decision == ControlAudio || decision == ViewAudio;
        const bool prompt = decision != Automatic && decision != Trusted;
        QCOMPARE(host.peerUpdate()->localVersion(), hostVersion);
        QCOMPARE(host.state(), Session::Idle);
        QJsonObject setup{{"hostVersion", hostVersion}, {"viewerVersion", viewerVersion},
                          {"account", account}, {"assist", assist}, {"otherUser", kind == AssistOther},
                          {"control", control}, {"sound", sound}, {"deny", decision == Deny},
                          {"observeRevoke", observe}, {"viewerStops", end == ViewerStops}, {"route", route}};
        if (account) {
            auto *a = host.account();
            QVERIFY(hub && a->online());
            setup["port"] = int(hub->directory.serverPort());
            setup["pin"] = hub->identity.pin();
            setup["password"] = hub->password;
            setup["id"] = a->id();
            if (assist) {
                a->setAssistance(true);
                QTRY_COMPARE(a->verificationCode().size(), 6);
                setup["number"] = a->deviceNumber();
                setup["code"] = a->verificationCode();
            }
        } else {
            host.host(ip);
            QCOMPARE(host.state(), Session::Listening);
            setup["port"] = int(host.listeningPort());
            setup["code"] = host.code();
        }

        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy releases(&host, &Session::releaseRequested);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        QStringList stages;
        bool prompted = false;
        QByteArray output;
        // Exercise the production pressed-key/button tracking while replacing
        // the Win32 injection boundary with an in-memory recorder.
        QList<wire::Input> injected;
        NativeInput sink([&](const wire::Input &event) { injected.append(event); return true; });
        QProcess child;
        connect(&host, &Session::inputReceived, &child, [&](const wire::Input &event) {
            QVERIFY(sink.apply(event));
        });
        connect(&host, &Session::releaseRequested, &child, [&] { sink.release(); });
        connect(&host, &Session::stateChanged, &child, [&] {
            prompted |= host.state() == Session::Authorizing;
        });
        connect(&host, &Session::routeChanged, &child, [&] {
            if (host.state() == Session::Connecting && !stages.contains(host.routeLabel()))
                stages.append(host.routeLabel());
        });
        child.setWorkingDirectory(dir);
        child.setProcessChannelMode(QProcess::MergedChannels);
        connect(&child, &QProcess::readyReadStandardOutput, &child, [&] {
            output += child.readAllStandardOutput();
        });
        child.start(viewerExe, {"--viewer"});
        QVERIFY(child.waitForStarted(5000));
        const auto line = QJsonDocument(setup).toJson(QJsonDocument::Compact) + '\n';
        QCOMPARE(child.write(line), line.size());
        child.closeWriteChannel();
        const auto stopped = [&] { return child.state() == QProcess::NotRunning; };
        const auto ready = [&] {
            return (host.state() == Session::Authorizing || host.state() == Session::Sharing)
                && output.contains(barrier);
        };
        QTRY_VERIFY_WITH_TIMEOUT(ready() || stopped(), 22000);
        QVERIFY2(ready(), output.constData());
        if (!observe) QCOMPARE(prompted, prompt);
        QCOMPARE(host.routeLabel(), route);
        QCOMPARE(host.viaRelay(), route == relayRoute);
        QCOMPARE(host.accountSession(), account);
        QCOMPARE(host.account()->assistanceSession(), assist);
        if (account) {
            QStringList expected{lanRoute};
            if (route != lanRoute) expected << udpRoute;
            if (route == relayRoute) expected << relayRoute;
            QCOMPARE(stages, expected);
        }
        if (observe) {
            // Only the original release pair may reproduce the unsafe upgrade.
            QVERIFY(!host.trustedPeer());
            if (frozenRelease && viewerVersion == "0.10.1" && hostVersion == "0.11.0") {
                QCOMPARE(host.state(), Session::Sharing);
                QVERIFY(host.property("autoGranted").toBool() && host.controlAllowed() && !host.audioAllowed());
                qWarning("v0.10.1 deletion -> v0.11.0 default granted control without a prompt");
            } else {
                QCOMPARE(host.state(), Session::Authorizing);
                QVERIFY(prompted && !host.property("autoGranted").toBool());
                QVERIFY(!host.controlAllowed() && !host.audioAllowed() && !host.canSendFrame());
                qInfo("Reopened profile requires confirmation");
            }
            host.stop();
        } else if (prompt) {
            QCOMPARE(host.state(), Session::Authorizing);
            QVERIFY(!host.controlAllowed() && !host.audioAllowed() && !host.canSendFrame());
            host.sendFrame("before grant");
            if (assist || decision == GrantAdmin) {
                const bool adminGrant = assist && host.elevated();
                host.approve(true, false, !adminGrant, adminGrant);
                QCOMPARE(host.state(), Session::Authorizing);
                QVERIFY(!host.trustedPeer());
            }
            if (decision == Deny) host.reject();
            else host.approve(control, sound, decision == GrantTrust, decision == GrantAdmin);
        }

        if (decision != Deny && !observe) {
            QCOMPARE(host.state(), Session::Sharing);
            QCOMPARE(host.controlAllowed(), control);
            QCOMPARE(host.audioAllowed(), sound);
            QCOMPARE(host.trustedPeer(), decision == Trusted || decision == GrantTrust || decision == GrantAdmin);
            QCOMPARE(host.property("autoGranted").toBool(), decision == Automatic);
            QCOMPARE(host.canSwitchDisplay(), control);
            QImage image(frameSize, QImage::Format_RGB32);
            image.fill(Qt::blue);
            host.sendAudio(audio::encode(audio::PcmBlock{}));
            QTRY_VERIFY(host.canSendFrame());
            host.sendFrame(codec::encode(image));
            QTRY_VERIFY(acks.size() == 1 || stopped());
            QVERIFY2(acks.size() == 1, output.constData());
            QTRY_COMPARE(host.videoSettings().displayLimit, limit);
            QCOMPARE(inputs.size(), control ? 2 : 0);
            QCOMPARE(releases.size(), control ? 1 : 0);
            if (control) {
                QVERIFY(inputs[0][0].value<wire::Input>() == pressed);
                QVERIFY(inputs[1][0].value<wire::Input>() == held);
                const QList<wire::Input> expected{{wire::Input::Move, 0, pressed.x, pressed.y},
                                                 pressed, {wire::Input::Up, 1}, held};
                QVERIFY(injected == expected);
            }
            host.stopAudio();
            codec::VideoEncoder encoder;
            const auto avc = encoder.encode(image, {720, 60, 12000, false, false});
            QVERIFY(!avc.isEmpty() && !avc.startsWith("\xff\xd8"));
            QTRY_VERIFY(host.canSendFrame());
            host.sendFrame(avc);
            QTRY_VERIFY(acks.size() == 2 || stopped());
            QVERIFY2(acks.size() == 2, output.constData());
            if (end == ViewerStops) host.inputBlocked();
            else if (end == Revoke) host.revokePeer();
            else host.stop();
        }
        QTRY_VERIFY_WITH_TIMEOUT(stopped(), 8000);
        output += child.readAllStandardOutput();
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(inputs.size(), control ? 2 : 0);
        QCOMPARE(acks.size(), decision == Deny || observe ? 0 : 2);
        if (control) {
            QCOMPARE(injected.size(), 5);
            const wire::Input up{wire::Input::KeyUp, held.code};
            QVERIFY(injected.last() == up);
        } else {
            QVERIFY(injected.isEmpty());
        }
        QCOMPARE(releases.size(), control ? 2 : 1);
        QVERIFY(!host.controlAllowed() && !host.audioAllowed() && !host.displayNegotiated());
        QVERIFY(!host.accountSession() && !host.property("autoGranted").toBool());
        if (account) {
            QVERIFY(host.account()->online());
            if (kind != AssistOther) {
                // Repeated viewers must have loaded the same isolated profile.
                QTRY_COMPARE(host.account()->devices().size(), 2);
                QVERIFY(!peerDevice(host.account()).isEmpty());
                QTRY_VERIFY(!peerDevice(host.account())["online"].toBool());
            }
        }
    }

private slots:
    void initTestCase()
    {
        QVERIFY(lan::initTls());
        QVERIFY(QFileInfo::exists(viewerExe));
        qInfo().noquote() << "Host / Hub" << hostVersion << "Viewer" << viewerVersion;
    }

    void manual_data()
    {
        QTest::addColumn<int>("grant");
        QTest::newRow("deny") << int(Deny);
        QTest::newRow("view") << int(View);
        QTest::newRow("view-audio") << int(ViewAudio);
        QTest::newRow("control") << int(Control);
        QTest::newRow("control-audio") << int(ControlAudio);
    }

    void manual()
    {
        QFETCH(int, grant);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Session host(loop, 0, dir.filePath("host.dat"));
        exchange(host, dir.path(), Decision(grant), grant == Control ? ViewerStops : HostStops,
                 Manual, lanRoute);
    }

    void routes_data()
    {
        QTest::addColumn<QString>("route");
        QTest::addColumn<bool>("assistance");
        QTest::newRow("same-lan") << lanRoute << false;
        QTest::newRow("same-punch") << udpRoute << false;
        QTest::newRow("same-relay") << relayRoute << false;
        QTest::newRow("assist-lan") << lanRoute << true;
        QTest::newRow("assist-punch") << udpRoute << true;
        QTest::newRow("assist-relay") << relayRoute << true;
    }

    void routes()
    {
        QFETCH(QString, route);
        QFETCH(bool, assistance);
        Hub hub;
        QVERIFY(hub.start(route != relayRoute));
        Session host(route == lanRoute ? loop : QList<lan::Endpoint>{}, 0, hub.dir.filePath("host.dat"));
        hub.login(host);
        QTRY_VERIFY(host.account()->online());
        const bool automatic = hostVersion != "0.10.1" && !assistance;
        exchange(host, hub.dir.path(), automatic ? Automatic : Control, HostStops,
                 assistance ? AssistOther : SameAccount, route, &hub);
        QVERIFY(host.account()->trustedDevices().isEmpty());
    }

    void trustAndAssistance()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.dir.filePath("host.dat"));
        auto *a = host.account();
        hub.login(host);
        QTRY_VERIFY(a->online());
        if (hostVersion != "0.10.1") {
            QVERIFY(a->property("allowSameAccountControl").toBool());
            QVERIFY(a->setProperty("allowSameAccountControl", false));
            QVERIFY(!a->property("allowSameAccountControl").toBool());
        }
        const auto call = [&](Decision decision, Kind kind = SameAccount) {
            exchange(host, hub.dir.path(), decision, HostStops, kind, lanRoute, &hub);
            return !QTest::currentTestFailed();
        };
        QVERIFY(call(View));
        QVERIFY(call(GrantTrust));
        QVERIFY(call(Trusted));
        host.setElevated(true);
        QVERIFY(call(GrantAdmin)); // ordinary trust cannot silently become administrator trust
        QCOMPARE(a->trustedDevices().size(), 1);
        QVERIFY(a->trustedDevices().first().toMap()["administrator"].toBool());
        QVERIFY(call(Trusted));
        QVERIFY(call(View, AssistSame)); // even the trusted identity needs explicit consent
    }

    void profileMigration_data()
    {
        QTest::addColumn<bool>("revoked");
        QTest::addColumn<bool>("otherGrant");
        QTest::newRow("trusted") << false << false;
        QTest::newRow("revoked") << true << false;
        if (!frozenRelease)
            QTest::newRow("revoked-with-other-grant") << true << true;
    }

    void profileMigration()
    {
        QFETCH(bool, revoked);
        QFETCH(bool, otherGrant);
        Hub hub;
        QVERIFY(hub.start());
        QProcess writer;
        writer.setWorkingDirectory(hub.dir.path());
        writer.setProcessChannelMode(QProcess::MergedChannels);
        writer.start(viewerExe, {"--write-profile"});
        QVERIFY(writer.waitForStarted(5000));
        const QJsonObject args{{"writer", viewerVersion}, {"revoked", revoked}, {"otherGrant", otherGrant},
                               {"port", int(hub.directory.serverPort())}, {"pin", hub.identity.pin()},
                               {"password", hub.password}};
        const auto line = QJsonDocument(args).toJson(QJsonDocument::Compact) + '\n';
        QCOMPARE(writer.write(line), line.size());
        writer.closeWriteChannel();
        QTRY_COMPARE_WITH_TIMEOUT(writer.state(), QProcess::NotRunning, 12000);
        QVERIFY2(writer.exitStatus() == QProcess::NormalExit && writer.exitCode() == 0,
                 writer.readAll().constData());

        const auto path = hub.dir.filePath("host.dat");
        Session reader(loop, 0, path);
        auto *a = reader.account();
        QVERIFY(a->server() == ip + ":" + QString::number(hub.directory.serverPort()));
        QVERIFY(a->pin() == hub.identity.pin() && a->canResume());
        const auto ticket = Profiles(path).settings()["loginTicket"].toString();
        a->autoLogin();
        QTRY_VERIFY(a->online());
        const auto renewed = Profiles(path).settings()["loginTicket"].toString();
        QVERIFY(!ticket.isEmpty() && !renewed.isEmpty() && renewed != ticket);
        QString revokedId;
        if (revoked) {
            const auto viewerPath = hub.dir.filePath("viewer.dat");
            QVERIFY(QFileInfo::exists(viewerPath));
            Profiles peer(viewerPath), saved(path);
            QVERIFY(peer.select(hub.identity.pin(), "lab") && saved.select(hub.identity.pin(), "lab"));
            revokedId = peer.id();
            QVERIFY(revokedId.size() == 64 && revokedId != a->id());
            QVERIFY(!saved.trusted(revokedId) && !saved.trusted(revokedId, {}, true));
            if (viewerVersion != "0.10.1") {
                // Only inspect this case's synthetic profile. A marker must survive
                // login renewal exactly, with neither a key nor any privileges.
                QFile synthetic(path);
                QVERIFY(synthetic.open(QIODevice::ReadOnly));
                const auto profile = QJsonDocument::fromJson(protectUserData(synthetic.readAll(), false)).object();
                const auto entries = profile["grants"].toObject()[hub.identity.pin() + "/lab"].toObject();
                const QJsonObject marker{{"requireConfirmation", true}};
                QVERIFY(entries[revokedId].toObject() == marker);
            }
        }
        if (otherGrant) {
            QCOMPARE(a->trustedDevices().size(), 1);
            const auto remaining = a->trustedDevices().first().toMap();
            QCOMPARE(remaining["id"].toString(), QString(64, 'b'));
            QVERIFY(remaining["administrator"].toBool());
        } else if (revoked && frozenRelease && hostVersion == "0.10.1" && viewerVersion != "0.10.1") {
            // This release lists every stored entry. Accept exactly the verified
            // marker above, then require the real connection to prompt below.
            QCOMPARE(a->trustedDevices().size(), 1);
            const auto listed = a->trustedDevices().first().toMap();
            QCOMPARE(listed["id"].toString(), revokedId);
            QVERIFY(!listed["administrator"].toBool());
            qWarning("v0.10.1 lists the confirmation marker as a grant entry");
        } else if (revoked) {
            QVERIFY(a->trustedDevices().isEmpty());
        }
        exchange(reader, hub.dir.path(), revoked ? ObserveRevoke : Trusted,
                 HostStops, SameAccount, lanRoute, &hub);
        if (QTest::currentTestFailed() || !revoked) return;
        QCOMPARE(peerDevice(a)["id"].toString(), revokedId);
        if (frozenRelease) return;
        const auto peer = peerDevice(a)["id"].toString();
        a->disconnectForRestart();
        Session reopened(loop, 0, path);
        reopened.account()->autoLogin();
        QTRY_VERIFY(reopened.account()->online());
        exchange(reopened, hub.dir.path(), ObserveRevoke, HostStops, SameAccount, lanRoute, &hub);
        QCOMPARE(peerDevice(reopened.account())["id"].toString(), peer);
    }

    void revokeAndReopen()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto path = hub.dir.filePath("host.dat");
        QString hostId, viewerId;
        {
            Session host(loop, 0, path);
            hub.login(host);
            QTRY_VERIFY(host.account()->online());
            hostId = host.account()->id();
            const bool legacy = hostVersion == "0.10.1";
            if (legacy) {
                exchange(host, hub.dir.path(), GrantTrust, HostStops, SameAccount, lanRoute, &hub);
                if (QTest::currentTestFailed()) return;
            }
            exchange(host, hub.dir.path(), legacy ? Trusted : Automatic, Revoke, SameAccount, lanRoute, &hub);
            if (QTest::currentTestFailed()) return;
            QVERIFY(host.account()->trustedDevices().isEmpty());
            viewerId = peerDevice(host.account())["id"].toString();
            QVERIFY(!viewerId.isEmpty() && viewerId != hostId);
            host.account()->disconnectForRestart();
        }
        Session reopened(loop, 0, path);
        hub.login(reopened, false);
        QTRY_VERIFY(reopened.account()->online());
        QVERIFY(reopened.account()->id() == hostId);
        if (hostVersion != "0.10.1")
            QVERIFY(reopened.account()->property("allowSameAccountControl").toBool());
        exchange(reopened, hub.dir.path(), View, HostStops, SameAccount, lanRoute, &hub);
        if (QTest::currentTestFailed()) return;
        QVERIFY(peerDevice(reopened.account())["id"] == viewerId);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const auto args = app.arguments();
    if (args.size() == 2 && (args[1] == "--viewer" || args[1] == "--write-profile")) {
        Peer peer;
        return QTest::qExec(&peer, QStringList{args.front(), args[1] == "--viewer" ? "exchange" : "writeProfile"});
    }
    InteropTests host;
    if (args.size() >= 5 && args[1] == "--pair") {
        host.hostVersion = args[2];
        host.viewerVersion = args[3];
        host.viewerExe = QFileInfo(args[4]).absoluteFilePath();
        return QTest::qExec(&host, QStringList{args.front()} + args.mid(5));
    }
    Session local(loop, 0);
    host.hostVersion = host.viewerVersion = local.peerUpdate()->localVersion();
    host.viewerExe = app.applicationFilePath();
    return QTest::qExec(&host, argc, argv);
}

#include "interop_tests.moc"
