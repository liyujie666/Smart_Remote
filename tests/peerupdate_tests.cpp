#include "session.h"
#include "updater.h"
#include "testupdates.h"
#include "testhub.h"
#include "identity.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include <QStandardPaths>
#include <QtTest>

namespace {
const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
const QString ip = QStringLiteral("127.0.0.1");
}

class PeerUpdateTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(lan::initTls());
    }

    void offerPolicy_data()
    {
        QTest::addColumn<QString>("version");
        QTest::addColumn<bool>("control");
        QTest::addColumn<int>("policy");
        QTest::addColumn<bool>("offered");
        QTest::addColumn<bool>("available");
        QTest::newRow("matching") << QString("0.9.1") << true << 0 << false << false;
        QTest::newRow("newer host") << QString("0.10.0") << true << 0 << false << false;
        QTest::newRow("older host") << QString("0.8.0") << true << 0 << true << true;
        QTest::newRow("read only") << QString("0.8.0") << false << 0 << false << false;
        QTest::newRow("portable") << QString("0.8.0") << true << 1 << true << false;
        QTest::newRow("opt out") << QString("0.8.0") << true << 2 << true << false;
        QTest::newRow("no launcher") << QString("0.8.0") << true << 3 << true << false;
        QTest::newRow("standard launcher") << QString("0.8.0") << true << 4 << true << true;
    }

    void offerPolicy()
    {
        QFETCH(QString, version);
        QFETCH(bool, control);
        QFETCH(int, policy);
        QFETCH(bool, offered);
        QFETCH(bool, available);
        Session host(loop, 0);
        host.setElevated(policy >= 3);
        TestUpdateNetwork network;
        network.status = 404;
        Updater updater(host, &network);
        updater.m_runtime = policy == 1 ? QByteArray{} : QByteArray(32, 'x');
        updater.m_allowPeerUpdates = policy != 2;
        updater.setHasStandardLauncher(policy == 4);
        host.peerUpdate()->m_localVersion = version;
        host.host(ip);
        Session viewer(loop, host.listeningPort());
        auto *job = viewer.peerUpdate();
        job->m_localVersion = "0.9.1";
        viewer.join(ip, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(control);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QTRY_VERIFY(viewer.latency() >= 0);
        QCOMPARE(job->version(), control ? version : QString{});
        QCOMPARE(job->offered(), offered);
        QCOMPARE(job->available(), available);
        QVERIFY(network.requests.isEmpty());
        if (!available) {
            job->request();
            QVERIFY(!job->busy());
            return;
        }
        job->request();
        job->request();
        QTRY_COMPARE(network.requests.size(), 2);
        QCOMPARE(network.requests.first(),
                 QUrl("https://47.93.200.196/smartremote/releases/download/v0.9.1/SmartRemote-Windows-x64.json"));
        QCOMPARE(network.requests.last(),
                 QUrl("https://github.com/liyujie666/Smart_Remote/releases/download/v0.9.1/SmartRemote-Windows-x64.json"));
        QTRY_VERIFY(!job->busy());
        QVERIFY(viewer.notice().contains("失败"));
        QCOMPARE(host.state(), Session::Sharing);
        QCOMPARE(viewer.state(), Session::Viewing);
        QSignalSpy inputs(&host, &Session::inputReceived);
        viewer.sendInput({wire::Input::Move, 0, 53, 37});
        QTRY_COMPARE(inputs.count(), 1);
    }

    void cancelAndExpiry()
    {
        Session host(loop, 0);
        TestUpdateNetwork network;
        network.delay = 2000;
        Updater updater(host, &network);
        updater.m_runtime = QByteArray(32, 'x');
        updater.m_allowPeerUpdates = true;
        host.peerUpdate()->m_localVersion = "0.12.7";
        host.host(ip);
        Session viewer(loop, host.listeningPort());
        auto *job = viewer.peerUpdate();
        job->m_localVersion = "1.0.0";
        viewer.join(ip, host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(job->available());
        host.transfer()->setPanelOpen(true);
        job->request();
        QTRY_VERIFY(!job->busy());
        QVERIFY(network.requests.isEmpty());
        host.transfer()->setPanelOpen(false);
        job->request();
        QTRY_COMPARE(updater.phase(), Updater::Checking);
        host.peerUpdate()->cancel();
        QTRY_VERIFY(!job->busy());
        QCOMPARE(updater.phase(), Updater::Idle);
        QCOMPARE(viewer.state(), Session::Viewing);
        job->request();
        QTRY_COMPARE(updater.phase(), Updater::Checking);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(updater.phase(), Updater::Idle);
        QVERIFY(!job->busy() && !job->offered());
        QVERIFY(!host.peerUpdate()->restore({}, QDateTime::currentMSecsSinceEpoch() - 1));
    }

    void restart_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"lan", "manualRelay", "accountLan", "accountRelay", "accountPunch", "process",
                                 "accountProcess", "rollback", "accountRollback", "accountExpiredLogin",
                                 "expired", "damaged", "wrongVersion", "backupPackage"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void restart()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_RELEASE_DIR")) QSKIP("Run with build.ps1 -Installer");
        QFETCH(QString, mode);
        const auto manifest = releaseFile("SmartRemote-Windows-x64.json");
        const auto release = updates::parseManifest(manifest);
        QVERIFY(release);
        auto patch = releaseFile("SmartRemote-Update-x64.exe");
        QVERIFY(!patch.isEmpty());
        if (mode == "damaged") patch[0] ^= 1;
        const bool account = mode.startsWith("account");
        const bool relayed = mode == "manualRelay" || (account && mode != "accountLan");
        const bool rollback = mode == "rollback" || mode == "accountRollback";
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Identity identity;
        const auto key = relay::nonce();
        RelayServer relayServer(key);
        PunchServer punch;
        Directory directory(relayServer, punch);
        if (mode == "accountExpiredLogin") directory.updateLoginLifetimeMs = 1;
        QVERIFY(relayServer.listen(QHostAddress::LocalHost, 0));
        const auto relayAddress = ip + ":" + QString::number(relayServer.serverPort());
        Session host(account && relayed ? QList<lan::Endpoint>{} : loop, 0, dir.filePath("host.dat"));
        host.peerUpdate()->m_localVersion = "0.0.1";
        TestUpdateNetwork network;
        network.replies = {manifest, patch};
        if (mode == "backupPackage") {
            network.replies = {manifest, patch.left(2048), patch};
            network.errors = {QNetworkReply::NoError, QNetworkReply::RemoteHostClosedError};
        }
        Updater updater(host, &network);
        updater.m_allowPeerUpdates = true;
        updater.m_runtime = release->runtime;
        if (!account && !relayed) host.host(ip);
        Session viewer(loop, host.listeningPort(), dir.filePath("viewer.dat"));
        auto *job = viewer.peerUpdate();
        job->m_localVersion = mode == "wrongVersion" ? "1.9.9" : release->version;
        if (account) {
            // This fixture explicitly shares audio, so ask for manual approval.
            host.account()->setAllowSameAccountControl(false);
            directory.registrationOpen = true;
            QVERIFY(identity.open(dir.filePath("identity.pem")));
            QVERIFY(directory.setup(dir.filePath("accounts.json"), identity.certificate, identity.key));
            if (mode == "accountRelay") QVERIFY(directory.listen(QHostAddress::LocalHost, 0));
            else QVERIFY(listenTestHub(directory, punch, QHostAddress::LocalHost));
            const auto server = ip + ':' + QString::number(directory.serverPort());
            const auto password = QString::fromLatin1(relay::nonce().toHex());
            host.account()->login(server, identity.pin(), "peerupdates", password, "host", true);
            QTRY_VERIFY(host.account()->online());
            viewer.account()->login(server, identity.pin(), "peerupdates", password, "viewer", false);
            QTRY_COMPARE(viewer.account()->devices().size(), 2);
            viewer.account()->call(host.account()->id());
        } else if (relayed) {
            host.hostRelay(relayAddress, QString::fromLatin1(key.toHex()));
            QTRY_COMPARE(host.state(), Session::Listening);
            viewer.joinRelay(relayAddress, host.code());
        } else viewer.join(ip, host.code());
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 15000);
        if (mode == "accountPunch") QCOMPARE(host.routeLabel(), QString("P2P 打洞直连"));
        host.approve(true, true);
        QTRY_VERIFY(job->available());
        QSignalSpy install(host.peerUpdate(), &PeerUpdate::restartRequested);
        QSignalSpy clicks(&host, &Session::inputReceived);
        job->request();
        viewer.sendInput({wire::Input::Down, 1, 32, 12});
        if (mode == "damaged" || mode == "wrongVersion") {
            QTRY_VERIFY(!job->busy());
            QVERIFY(!updater.m_prepared && install.isEmpty());
            QCOMPARE(viewer.state(), Session::Viewing);
            QCOMPARE(network.requests.size(), mode == "wrongVersion" ? 1 : 2);
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(!install.isEmpty() || !job->busy(), 5000);
        QVERIFY2(!install.isEmpty(), qPrintable(host.notice()));
        QVERIFY(updater.m_prepared);
        QCOMPARE(clicks.size(), 0);
        QCOMPARE(network.requests.size(), mode == "backupPackage" ? 3 : 2);
        if (mode == "backupPackage") {
            QCOMPARE(network.requests.at(1).host(), "47.93.200.196");
            QCOMPARE(network.requests.last().host(), "github.com");
            QCOMPARE(updater.m_manifest, manifest);
        }
        QCOMPARE(network.requests.last().fileName(), "SmartRemote-Update-x64.exe");
        const auto id = host.account()->id(), number = host.account()->deviceNumber();
        // Replace only the installer/process boundary. The real signed
        // package, Windows handoff and new TLS handshake are exercised.
        updater.m_prepared = false;
        host.stop();
        if (account) host.account()->disconnectForRestart(); // the old process and its TLS login are gone
        QTRY_VERIFY(job->reconnecting());
        QVERIFY(job->secondsLeft() > 0 && job->secondsLeft() <= 120);
        if (mode == "process" || mode == "accountProcess") {
            QProcess child;
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert("SR_TEST_RESUME_CHILD", "1");
            if (account) {
                environment.insert("SR_TEST_HOST_PROFILE", dir.filePath("host.dat"));
                environment.insert("SR_TEST_HOST_NUMBER", number);
            }
            child.setProcessEnvironment(environment);
            child.setProcessChannelMode(QProcess::MergedChannels);
            QSignalSpy frames(&viewer, &Session::frameReceived);
            child.start(QCoreApplication::applicationFilePath(), {"resumeChild"});
            QTRY_VERIFY_WITH_TIMEOUT(!frames.isEmpty() || child.state() == QProcess::NotRunning, 12000);
            QVERIFY2(!frames.isEmpty(), child.readAll().constData());
            viewer.frameDecoded();
            QCOMPARE(job->version(), release->version);
            QVERIFY(!job->busy());
            viewer.sendInput({wire::Input::Move, 0, 500, 600});
            QTRY_COMPARE_WITH_TIMEOUT(child.state(), QProcess::NotRunning, 6000);
            QCOMPARE(child.exitStatus(), QProcess::NormalExit);
            QVERIFY2(child.exitCode() == 0, child.readAll().constData());
            QTRY_COMPARE(viewer.state(), Session::Idle);
            return;
        }
        if (mode == "expired") job->m_deadline = QDeadlineTimer(0);
        Session next(loop, 0, dir.filePath("host.dat"));
        next.peerUpdate()->m_localVersion = rollback ? "0.0.1" : release->version;
        Updater replacement(next, &network);
        replacement.m_runtime = release->runtime;
        replacement.m_allowPeerUpdates = true;
        replacement.resumeAfterUpdate();
        QVERIFY2(next.peerUpdate()->restoring(), qPrintable(next.notice()));
        if (mode == "expired") {
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QVERIFY(!job->busy());
            QCOMPARE(job->secondsLeft(), -1);
            QVERIFY(viewer.notice().contains("超时"));
            next.peerUpdate()->cancel();
            QCOMPARE(next.state(), Session::Idle);
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(next.state(), Session::Sharing, 7500);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        if (account) {
            QTRY_VERIFY(!next.account()->busy());
            if (mode == "accountExpiredLogin") {
                QVERIFY(!next.account()->online());
                QVERIFY(next.account()->error().contains("失效"));
            } else {
                QVERIFY2(next.account()->online(), qPrintable(next.account()->error()));
                QCOMPARE(next.account()->id(), id);
                QCOMPARE(next.account()->deviceNumber(), number);
                QVERIFY(!next.account()->assistanceEnabled());
            }
            QVERIFY(viewer.account()->online());
        } else QVERIFY(!next.account()->online() && !next.account()->busy());
        QCOMPARE(viewer.viaRelay(), relayed);
        QVERIFY(job->busy());
        QVERIFY(next.controlAllowed() && next.audioAllowed());
        QVERIFY(!next.trustedPeer() && !next.elevated());
        QSignalSpy frames(&viewer, &Session::frameReceived);
        next.sendFrame("new-frame");
        QTRY_COMPARE(frames.size(), 1);
        viewer.frameDecoded();
        QVERIFY(!job->busy());
        QCOMPARE(job->offered(), rollback);
        QCOMPARE(job->rolledBack(), rollback);
        QCOMPARE(job->secondsLeft(), -1);
        QVERIFY(viewer.notice().contains(rollback ? "仍为" : "已更新"));
        if (rollback) {
            // A v0.8.0/1 host announces Supported even after consuming
            // the one-use relay registration. The viewer must guard too.
            job->m_availability = PeerUpdate::Supported;
            QVERIFY(!job->available());
            viewer.clearNotice();
            QVERIFY(job->detail().contains("仍为"));
            job->request();
            QVERIFY(!job->busy());
            QCOMPARE(network.requests.size(), 2);
        }
        QSignalSpy resumed(&next, &Session::inputReceived);
        viewer.sendInput({wire::Input::Move, 0, 500, 600});
        QTRY_COMPARE(resumed.count(), 1);
        const auto onlineWithState = [&](const QString &deviceId, bool busy) {
            for (const auto &entry : viewer.account()->devices()) {
                const auto row = entry.toMap();
                if (row["id"].toString() == deviceId)
                    return row["online"].toBool() && row["busy"].toBool() == busy;
            }
            return false;
        };
        if (account && mode != "accountExpiredLogin")
            QTRY_VERIFY(onlineWithState(id, true));
        viewer.stop();
        QTRY_COMPARE(next.state(), Session::Idle);
        QVERIFY(!job->rolledBack());
        if (account && mode != "accountExpiredLogin") {
            QVERIFY(next.account()->online());
            QVERIFY(!next.account()->allowSameAccountControl());
            // The hub receives two independent presence updates. The last row
            // is the viewer and can become idle before the host is callable.
            QTRY_VERIFY(onlineWithState(id, false) && onlineWithState(viewer.account()->id(), false));
            viewer.account()->call(id);
            QTRY_COMPARE_WITH_TIMEOUT(next.state(), Session::Authorizing, 15000);
            next.reject();
            QTRY_COMPARE(viewer.state(), Session::Idle);
        }
        replacement.resumeAfterUpdate();
        QCOMPARE(next.state(), Session::Idle); // single use
    }

    void resumeChild()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_RESUME_CHILD")) QSKIP("Launched by restart:process");
        const auto release = updates::parseManifest(releaseFile("SmartRemote-Windows-x64.json"));
        QVERIFY(release);
        Session replacement(loop, 0, qEnvironmentVariable("SR_TEST_HOST_PROFILE"));
        replacement.peerUpdate()->m_localVersion = release->version;
        Updater updater(replacement);
        updater.m_runtime = release->runtime;
        updater.m_allowPeerUpdates = true;
        updater.resumeAfterUpdate();
        QTRY_COMPARE_WITH_TIMEOUT(replacement.state(), Session::Sharing, 7000);
        if (qEnvironmentVariableIsSet("SR_TEST_HOST_NUMBER")) {
            QTRY_VERIFY(!replacement.account()->busy());
            QVERIFY2(replacement.account()->online(), qPrintable(replacement.account()->error()));
            QCOMPARE(replacement.account()->deviceNumber(), qEnvironmentVariable("SR_TEST_HOST_NUMBER"));
        }
        QSignalSpy inputs(&replacement, &Session::inputReceived);
        replacement.sendFrame("fresh-process");
        QTRY_COMPARE(inputs.size(), 1);
        QCOMPARE(inputs.first().first().value<wire::Input>().x, 500);
        replacement.stop();
    }
};

QTEST_GUILESS_MAIN(PeerUpdateTests)
#include "peerupdate_tests.moc"
