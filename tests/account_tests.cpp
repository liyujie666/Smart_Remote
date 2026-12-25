#include "session.h"
#include "identity.h"
#include "directory.h"
#include "punch.h"
#include "relayserver.h"
#include "relayprotocol.h"
#include "testhub.h"
#include <QtTest>
#include <QTemporaryDir>

namespace {
const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
const QString password = QString::fromLatin1(relay::nonce().toHex());
struct Hub {
    QTemporaryDir tmp;
    Identity identity;
    RelayServer relay{QByteArray{}};
    PunchServer punch;
    Directory directory{relay, punch};
    bool start(bool udp = true, QHostAddress address = QHostAddress::LocalHost)
    {
        directory.registrationOpen = true;
        return tmp.isValid() && identity.open(tmp.filePath("identity.pem"))
            && relay.listen(address, 0)
            && directory.setup(tmp.filePath("accounts.json"), identity.certificate, identity.key)
            && (udp ? listenTestHub(directory, punch, address) : directory.listen(address, 0));
    }
    QString server() const { return directory.serverAddress().toString() + ":" + QString::number(directory.serverPort()); }
    void login(Session &who, const QString &name, bool create = false)
    {
        who.account()->login(server(), identity.pin(), "Campus", password, name, create);
    }
};
}

class AccountTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QVERIFY(lan::initTls()); }

    void credentialsAndPin()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto file = hub.tmp.filePath("lab.dat");
        Session host(loop, 0, file);
        auto *a = host.account();
        QVERIFY(a->server().isEmpty());
        a->login({}, hub.identity.pin(), "campus", password, "lab", true);
        QVERIFY(!a->busy() && !a->online());
        QVERIFY(a->error().contains("地址"));
        a->login(hub.server(), QString(64, '0'), "campus", password, "lab", true);
        QTRY_VERIFY(!a->busy());
        QVERIFY2(a->error().contains("指纹"), qPrintable(a->error()));
        QVERIFY(!a->online());
        hub.login(host, "lab", true);
        QTRY_VERIFY(!a->busy());
        QVERIFY2(a->online(), qPrintable(a->error()));
        const auto id = a->id();
        QCOMPARE(a->user(), "campus");
        Session copy(loop, 0, file);
        QCOMPARE(copy.account()->server(), hub.server());
        QCOMPARE(copy.account()->pin(), hub.identity.pin());
        hub.login(copy, "lab");
        QTRY_VERIFY(!copy.account()->busy());
        QVERIFY(!copy.account()->online());
        a->logout();
        a->login(hub.server(), hub.identity.pin(), "campus", password + "x", "lab", false);
        QTRY_VERIFY(!a->busy());
        QVERIFY(!a->online());
        hub.login(copy, "new name");
        QTRY_COMPARE(copy.account()->id(), id);
        QTRY_COMPARE(copy.account()->devices().size(), 1);
        QCOMPARE(copy.account()->devices().first().toMap()["name"].toString(), "new name");
        QFile saved(file);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const auto data = saved.readAll();
        QVERIFY(!data.contains(password.toUtf8()));
        QVERIFY(!data.contains(id.toLatin1()));
        QVERIFY(!data.contains("campus"));
    }

    void routes_data()
    {
        QTest::addColumn<bool>("lanAvailable");
        QTest::addColumn<bool>("udp");
        QTest::addColumn<QString>("route");
        QTest::newRow("lan") << true << true << QString("局域网直连");
        QTest::newRow("punch") << false << true << QString("P2P 打洞直连");
        QTest::newRow("relay") << false << false << QString("服务器中继");
    }

    void routes()
    {
        QFETCH(bool, lanAvailable);
        QFETCH(bool, udp);
        QFETCH(QString, route);
        Hub hub;
        const auto address = QHostAddress(qEnvironmentVariable("SR_TEST_BIND", "127.0.0.1"));
        const QList<lan::Endpoint> local{{address, address.isLoopback() ? 8 : 32}};
        hub.directory.registrationLocalOnly = true;
        QVERIFY(hub.start(udp, address));
        Session host(lanAvailable ? local : QList<lan::Endpoint>{}, 0, hub.tmp.filePath("host.dat"));
        Session viewer(local, 0, hub.tmp.filePath("viewer.dat"));
        hub.login(host, "实验室电脑", true);
        QTRY_VERIFY(!host.account()->busy());
        QVERIFY2(host.account()->online(), qPrintable(host.account()->error()));
        hub.login(viewer, "笔记本");
        QTRY_COMPARE(viewer.account()->devices().size(), 2);
        QCOMPARE(viewer.account()->devices().first().toMap()["id"].toString(), viewer.account()->id());
        QStringList stages;
        connect(&host, &Session::routeChanged, this, [&] {
            if (host.state() == Session::Connecting && !stages.contains(host.routeLabel()))
                stages.append(host.routeLabel());
        });
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy inputs(&host, &Session::inputReceived);
        viewer.account()->call(host.account()->id());
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 13000);
        QTRY_COMPARE(viewer.state(), Session::Waiting);
        QCOMPARE(host.routeLabel(), route);
        QCOMPARE(viewer.routeLabel(), route);
        QCOMPARE(viewer.viaRelay(), !udp);
        QStringList expected{"局域网直连"};
        if (!lanAvailable) expected.append("P2P 打洞直连");
        if (!udp) expected.append("服务器中继");
        QCOMPARE(stages, expected);
        host.sendFrame("too soon");
        viewer.sendInput({wire::Input::Move, 0, 12, 34});
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.displayNegotiated() && viewer.displayNegotiated());
        QVERIFY(host.canSwitchDisplay() && viewer.canSwitchDisplay());
        QSignalSpy modes(&host, &Session::desktopModeRequested);
        viewer.requestDesktopMode({1920, 1080});
        QTRY_COMPARE(modes.size(), 1);
        QCOMPARE(modes.first().first().toSize(), QSize(1920, 1080));
        host.reportDesktopMode({1920, 1080}, {1920, 1080}, true);
        QTRY_COMPARE(viewer.desktopPixels(), QSize(1920, 1080));
        viewer.requestDisplay({1280, 800});
        QTRY_COMPARE(host.videoSettings().displayLimit, QSize(1280, 800));
        QVERIFY(!host.trustedPeer());
        const QByteArray payload(256 * 1024 + 3, 'V');
        host.sendFrame(payload);
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(frames.first().first().toByteArray(), payload);
        viewer.frameDecoded();
        viewer.sendInput({wire::Input::Move, 0, 50, 80});
        QTRY_COMPARE(inputs.size(), 1);
        QCOMPARE(inputs.first().first().value<wire::Input>().x, 50);
        viewer.account()->logout();
        QTRY_COMPARE(host.state(), Session::Idle);
        QTRY_VERIFY([&] {
            for (const auto &v : host.account()->devices())
                if (!v.toMap()["online"].toBool()) return true;
            return false;
        }());
    }

    void trustRequiresSameProfileAndCanBeRevokedOffline()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto file = hub.tmp.filePath("host.dat");
        Session viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        QString hostId;
        {
            Session host(loop, 0, file);
            hub.login(host, "lab", true);
            QTRY_VERIFY(host.account()->online());
            hostId = host.account()->id();
            hub.login(viewer, "laptop");
            QTRY_COMPARE(viewer.account()->devices().size(), 2);
            viewer.account()->call(hostId);
            QTRY_COMPARE(host.state(), Session::Authorizing);
            host.approve(false, false, true);
            QCOMPARE(host.state(), Session::Authorizing);
            QVERIFY(!host.trustedPeer());
            host.approve(true, true, true);
            QTRY_COMPARE(viewer.state(), Session::Viewing);
            QVERIFY(host.trustedPeer());
            host.account()->logout();
            QTRY_COMPARE(viewer.state(), Session::Idle);
        }
        Session reopened(loop, 0, file);
        hub.login(reopened, "lab");
        QTRY_COMPARE(reopened.account()->id(), hostId);
        QTRY_COMPARE(reopened.account()->devices().size(), 2);
        reopened.setElevated(true);
        viewer.account()->call(hostId);
        QTRY_COMPARE(reopened.state(), Session::Authorizing);
        QVERIFY(!reopened.trustedPeer());
        reopened.approve(true, false, true);
        QCOMPARE(reopened.state(), Session::Authorizing);
        reopened.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        reopened.setElevated(false);
        viewer.account()->call(hostId);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.controlAllowed() && !viewer.audioAllowed());
        viewer.stop();
        QTRY_COMPARE(reopened.state(), Session::Idle);
        Session sameName(loop, 0, hub.tmp.filePath("other.dat"));
        hub.login(sameName, "laptop");
        QTRY_COMPARE(sameName.account()->devices().size(), 3);
        QVERIFY(sameName.account()->id() != viewer.account()->id());
        sameName.account()->call(hostId);
        QTRY_COMPARE(reopened.state(), Session::Authorizing);
        QVERIFY(!reopened.trustedPeer());
        reopened.reject();
        QTRY_COMPARE(sameName.state(), Session::Idle);
        reopened.account()->logout();
        QCOMPARE(reopened.account()->trustedDevices().size(), 1);
        reopened.account()->revoke(viewer.account()->id());
        QCOMPARE(reopened.account()->trustedDevices().size(), 0);
        hub.login(reopened, "lab");
        QTRY_COMPARE(reopened.account()->devices().size(), 3);
        viewer.account()->call(hostId);
        QTRY_COMPARE(reopened.state(), Session::Authorizing);
        reopened.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }
};

QTEST_GUILESS_MAIN(AccountTests)
#include "account_tests.moc"
