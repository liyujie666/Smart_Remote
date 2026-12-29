#include "updater.h"
#include "session.h"
#include "testupdates.h"
#include <QStandardPaths>
#include <QtTest>

namespace {
const QUrl PrimaryLatest("https://47.93.200.196/smartremote/releases/latest/download/SmartRemote-Windows-x64.json");
const QUrl BackupLatest("https://github.com/liyujie666/Smart_Remote/releases/latest/download/SmartRemote-Windows-x64.json");

// Fail the primary only in the opt-in live fallback test. GitHub requests
// and redirects use Qt's normal HTTPS stack.
class PrimaryUnavailableNetwork final : public QNetworkAccessManager {
protected:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &request, QIODevice *data) override
    {
        if (request.url().host() == PrimaryLatest.host())
            return new TestUpdateReply(request, {}, 0, QNetworkReply::TimeoutError, {}, this);
        return QNetworkAccessManager::createRequest(op, request, data);
    }
};
}

class UpdateTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
    }

    void versionOrder()
    {
        QVERIFY(updates::newer("0.10.0", "0.9.9"));
        QVERIFY(updates::newer("1.0.0", "0.10.0"));
        for (auto invalid : {"0.6.0", "0.5.9", "1", "1.2", "1.2.3.4", "1.2.3-rc1", "1.02.3",
                             "v2.0.0", "../1.2.3", "1.2.3\n", "1.2.-1", "999999999999.2.3"})
            QVERIFY(!updates::newer(invalid, "0.6.0"));
    }

    void releaseUrls()
    {
        QVERIFY(updates::trustedUrl(PrimaryLatest));
        QVERIFY(updates::trustedUrl(BackupLatest));
        QVERIFY(updates::trustedUrl(QUrl("https://github.com/liyujie666/Smart_Remote/releases/download/v1.0.0/file")));
        QVERIFY(updates::trustedUrl(QUrl("https://release-assets.githubusercontent.com/asset?x=1")));
        for (auto url : {"http://release-assets.githubusercontent.com/a", "https://github.com/other/repo/",
                         "http://47.93.200.196/smartremote/releases/file", "https://47.93.200.196/smartremote/other/",
                         "https://47.93.200.196/smartremote/releases/../file", "https://47.93.200.196/smartremote/releases/%2e%2e/file",
                         "https://47.93.200.196/smartremote/releases%2ffile", "https://47.93.200.196/smartremote/releases/file?url=x",
                         "https://47.93.200.196:45875/smartremote/releases/", "https://47.93.200.196.example/smartremote/releases/",
                         "https://github.com.evil.test/file", "file:///C:/other", "https://objects.githubusercontent.com:81/",
                         "https://user@objects.githubusercontent.com/", "https://github.com@evil.test/name"})
            QVERIFY(!updates::trustedUrl(QUrl(url)));
    }

    void invalidManifests()
    {
        QVERIFY(!updates::parseManifest("{}"));
        QVERIFY(!updates::parseManifest(R"({"version":"1.2.3","setup":{"size":1}})"));
        QVERIFY(!updates::parseManifest(R"({"payload":"e30=","signature":"YmFk"})"));
        QVERIFY(!updates::parseManifest(QByteArray(32769, 'x')));
    }

    void checkingIsReadOnly()
    {
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        TestUpdateNetwork network;
        Updater updater(session, &network);
        updater.download();
        updater.install();
        QCOMPARE(network.requests.size(), 0);
        updater.check();
        updater.check();
        QCOMPARE(network.requests.size(), 1);
        QCOMPARE(network.requests.first(), PrimaryLatest);
        updater.cancel();
        QCoreApplication::processEvents();
        QCOMPARE(updater.phase(), Updater::Idle);
        QCOMPARE(network.requests.size(), 1);
        network.requests.clear();
        network.status = 404;
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QCOMPARE(network.requests, QList<QUrl>({PrimaryLatest, BackupLatest}));
        QVERIFY(updater.error().contains("GitHub"));
        network.requests.clear();
        network.status = 200;
        network.body = QByteArray(32769, 'x');
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QCOMPARE(network.requests, QList<QUrl>({PrimaryLatest}));
        network.body = "{}";
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QVERIFY(updater.error().contains("签名"));
        QCOMPARE(network.requests.size(), 2);
        network.redirect = QUrl("http://other.example.com/file");
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QVERIFY(updater.error().contains("地址"));
        updater.check();
        session.host("127.0.0.1");
        QCOMPARE(session.state(), Session::Listening);
        QCOMPARE(updater.phase(), Updater::Idle);
        updater.check();
        QCOMPARE(updater.phase(), Updater::Idle);
        session.stop();
    }

    void sourceIsolationAndCancellation()
    {
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        TestUpdateNetwork network;
        Updater updater(session, &network);
        network.redirect = BackupLatest;
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QVERIFY(updater.error().contains("地址"));
        QCOMPARE(network.requests.size(), 1);
        network.redirect.clear();
        network.status = 503;
        updater.check();
        network.redirect = PrimaryLatest;
        network.status = 200;
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QVERIFY(updater.error().contains("地址"));
        QCOMPARE(network.requests.size(), 3);
        network.redirect.clear();
        network.errors = {QNetworkReply::TimeoutError};
        updater.check();
        network.delay = 1000;
        QTRY_VERIFY(updater.usingBackup());
        QCOMPARE(updater.phase(), Updater::Checking);
        QCOMPARE(network.requests.size(), 5);
        updater.cancel();
        QCoreApplication::processEvents();
        QCOMPARE(updater.phase(), Updater::Idle);
        QVERIFY(!updater.m_reply);
        QCOMPARE(network.requests.size(), 5);
    }

    void dualSourceRelease()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_RELEASE_DIR")) QSKIP("Run with build.ps1 -Installer");
        const auto manifest = releaseFile("SmartRemote-Windows-x64.json");
        const auto release = updates::parseManifest(manifest);
        QVERIFY(release);
        const auto patch = releaseFile("SmartRemote-Update-x64.exe");
        const auto path = "download/v" + release->version + "/SmartRemote-Update-x64.exe";
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        TestUpdateNetwork network;
        Updater updater(session, &network);
        updater.m_runtime = release->runtime;
        QCoreApplication::setApplicationVersion("0.0.0");

        network.replies = {manifest.left(64), manifest, patch};
        network.errors = {QNetworkReply::RemoteHostClosedError};
        updater.check();
        network.redirect = QUrl("https://release-assets.githubusercontent.com/asset?x=1");
        QTRY_COMPARE(updater.phase(), Updater::Available);
        QVERIFY(updater.usingBackup());
        QCOMPARE(network.requests, QList<QUrl>({PrimaryLatest, BackupLatest}));
        updater.download();
        QTRY_COMPARE(updater.phase(), Updater::Ready);
        QCOMPARE(network.requests.size(), 3);
        QCOMPARE(network.requests.last(), QUrl("https://github.com/liyujie666/Smart_Remote/releases/" + path));
        updater.cancel();

        network.requests.clear();
        network.redirect.clear();
        network.replies = {manifest, patch.left(65537), patch};
        network.errors = {QNetworkReply::NoError, QNetworkReply::TimeoutError};
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Available);
        QVERIFY(!updater.usingBackup());
        updater.download();
        QTRY_COMPARE(updater.phase(), Updater::Ready);
        QVERIFY(updater.usingBackup());
        QCOMPARE(updater.received(), patch.size());
        QCOMPARE(network.requests.size(), 3);
        QCOMPARE(network.requests.at(1), QUrl("https://47.93.200.196/smartremote/releases/" + path));
        QCOMPARE(network.requests.last(), QUrl("https://github.com/liyujie666/Smart_Remote/releases/" + path));
        updater.cancel();

        network.requests.clear();
        network.replies = {manifest, patch.left(65537), patch};
        network.errors = {QNetworkReply::NoError, QNetworkReply::TimeoutError};
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Available);
        updater.download();
        network.delay = 1000;
        QTRY_VERIFY(updater.usingBackup());
        QCOMPARE(updater.phase(), Updater::Downloading);
        QCOMPARE(updater.received(), 0);
        const auto file = updater.m_file.fileName();
        updater.cancel();
        QCoreApplication::processEvents();
        QCOMPARE(updater.phase(), Updater::Available);
        QVERIFY(!QFile::exists(file));
        QCOMPARE(network.requests.size(), 3);
    }

    void runtimeReplacementRequiresAllOtherClientsToExit()
    {
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        Updater first(session);
        first.m_runtime = QByteArray(32, 'x');
        first.markRunning();
        QVERIFY(first.canReplaceRuntime());
        {
            Session other({{QHostAddress::LocalHost, 8}}, 0);
            Updater tray(other);
            tray.m_runtime = first.m_runtime;
            tray.markRunning();
            QVERIFY(!first.canReplaceRuntime());
            QVERIFY(!tray.canReplaceRuntime());
            first.m_patch = true;
            QVERIFY(first.canReplaceRuntime());
        }
        first.m_patch = false;
        QVERIFY(first.canReplaceRuntime());
    }

    void packagedRelease()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_RELEASE_DIR")) QSKIP("Run with build.ps1 -Installer");
        const auto manifest = releaseFile("SmartRemote-Windows-x64.json");
        const auto release = updates::parseManifest(manifest);
        QVERIFY(release);
        auto tampered = QJsonDocument::fromJson(manifest).object();
        auto contents = QByteArray::fromBase64(tampered["payload"].toString().toLatin1());
        contents.append(' ');
        tampered["payload"] = QString::fromLatin1(contents.toBase64());
        QVERIFY(!updates::parseManifest(QJsonDocument(tampered).toJson()));
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        TestUpdateNetwork network;
        Updater updater(session, &network);
        QCoreApplication::setApplicationVersion(release->version);
        network.body = manifest;
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Current);
        QCOMPARE(network.requests.size(), 1);
        QCoreApplication::setApplicationVersion("0.0.0");
        const auto patch = releaseFile("SmartRemote-Update-x64.exe");
        const auto full = releaseFile("SmartRemote-Setup-x64.exe");
        session.setElevated(true);
        updater.setHasStandardLauncher(true);
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Available);
        const auto checks = network.requests.size();
        updater.download();
        QCOMPARE(updater.phase(), Updater::Failed);
        QCOMPARE(network.requests.size(), checks);
        QVERIFY(updater.error().contains("普通模式"));
        session.setElevated(false);
        updater.setHasStandardLauncher(false);
        for (int mode : {0, 1, 2}) {
            updater.m_runtime = mode == 0 ? QByteArray{} : mode == 1 ? QByteArray(32, 'x') : release->runtime;
            const int before = network.requests.size();
            network.body = manifest;
            updater.check();
            QTRY_COMPARE(updater.phase(), Updater::Available);
            QCOMPARE(updater.patch(), mode == 2);
            updater.install();
            QCOMPARE(network.requests.size(), before + 1);
            network.body = mode == 2 ? patch : full;
            updater.download();
            QVERIFY2(updater.phase() == Updater::Downloading, qPrintable(updater.error()));
            updater.cancel();
            QCOMPARE(updater.phase(), Updater::Available);
            updater.download();
            QTRY_COMPARE(updater.phase(), Updater::Ready);
            QCOMPARE(network.requests.last().fileName(),
                     mode == 2 ? "SmartRemote-Update-x64.exe" : "SmartRemote-Setup-x64.exe");
            QVERIFY(network.requests.last().path().contains("/download/v" + release->version + "/"));
            const auto path = updater.m_file.fileName();
            QVERIFY(QFile::exists(path));
            if (mode == 0) {
                session.host("127.0.0.1");
                updater.install();
                QCOMPARE(session.state(), Session::Listening);
                session.stop();
            } else if (mode == 1) {
                QFile changed(path);
                QVERIFY(changed.open(QIODevice::WriteOnly | QIODevice::Truncate));
                changed.close();
                updater.install();
                QCOMPARE(updater.phase(), Updater::Failed);
            } else {
                updater.cancel();
            }
            QVERIFY(!QFile::exists(path));
        }
        for (int change : {-1, 0, 1}) {
            network.body = manifest;
            updater.check();
            QTRY_COMPARE(updater.phase(), Updater::Available);
            network.body = patch;
            if (change < 0) network.body.chop(1);
            else if (change > 0) network.body.append('x');
            else network.body[0] = 'x';
            const auto before = network.requests.size();
            updater.download();
            QTRY_COMPARE(updater.phase(), Updater::Failed);
            QCOMPARE(network.requests.size(), before + 1);
            QVERIFY(!QFile::exists(updater.m_file.fileName()));
        }
    }

    void publicRelease()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_PUBLIC_VERSION")) QSKIP("Optional live update check");
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        const bool forceBackup = qEnvironmentVariableIntValue("SR_TEST_FORCE_BACKUP") == 1;
        const bool requirePrimary = qEnvironmentVariableIntValue("SR_TEST_REQUIRE_PRIMARY") == 1;
        QVERIFY2(!(forceBackup && requirePrimary), "Conflicting live test options");
        PrimaryUnavailableNetwork unavailable;
        bool usedBackup = false;
        Updater updater(session, forceBackup ? &unavailable : nullptr);
        connect(&updater, &Updater::changed, this, [&] { usedBackup |= updater.usingBackup(); });
        connect(updater.m_network, &QNetworkAccessManager::finished, this, [](QNetworkReply *reply) {
            qInfo() << reply->url().host() << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()
                    << reply->error();
        });
        // Exercise startup polling with an actual signed, older runtime.
        // A matching runtime needs only the patch. Never launch an installer.
        QFile previous(qEnvironmentVariable("SR_TEST_PREVIOUS_MANIFEST"));
        if (!previous.fileName().isEmpty()) {
            QVERIFY(previous.open(QIODevice::ReadOnly));
            const auto installed = updates::parseManifest(previous.readAll());
            QVERIFY(installed);
            QCoreApplication::setApplicationVersion(installed->version);
            updater.m_runtime = installed->runtime;
            updater.m_automatic = true;
            updater.startAutomaticChecks();
            QTRY_VERIFY_WITH_TIMEOUT(updater.phase() != Updater::Idle && updater.phase() != Updater::Checking, 45000);
            QVERIFY2(updater.phase() == Updater::Available, qPrintable(updater.error()));
            QCOMPARE(updater.version(), qEnvironmentVariable("SR_TEST_PUBLIC_VERSION"));
            QCOMPARE(updater.patch(), installed->runtime == updater.m_release.runtime);
            updater.download();
            QTRY_VERIFY_WITH_TIMEOUT(updater.phase() != Updater::Downloading, 240000);
            QVERIFY2(updater.phase() == Updater::Ready, qPrintable(updater.error()));
            qInfo() << (updater.patch() ? "Verified automatic patch" : "Verified automatic full update")
                    << installed->version << updater.version()
                    << updater.received() << "bytes";
            updater.cancel();
        }
        QCoreApplication::setApplicationVersion("0.0.0");
        updater.check();
        QTRY_VERIFY_WITH_TIMEOUT(updater.phase() != Updater::Checking, 30000);
        QVERIFY2(updater.phase() == Updater::Available, qPrintable(updater.error()));
        QCOMPARE(updater.version(), qEnvironmentVariable("SR_TEST_PUBLIC_VERSION"));
        // Simulate the previous client's matching runtime. Never launch the download.
        updater.m_runtime = updater.m_release.runtime;
        updater.check();
        QTRY_COMPARE_WITH_TIMEOUT(updater.phase(), Updater::Available, 30000);
        QVERIFY(updater.patch());
        updater.download();
        QTRY_VERIFY_WITH_TIMEOUT(updater.phase() != Updater::Downloading, 60000);
        QVERIFY2(updater.phase() == Updater::Ready, qPrintable(updater.error()));
        qInfo() << "Verified public update" << updater.version() << updater.received() << "bytes";
        updater.cancel();
        QCoreApplication::setApplicationVersion(updater.version());
        updater.check();
        QTRY_COMPARE_WITH_TIMEOUT(updater.phase(), Updater::Current, 30000);
        if (requirePrimary) QVERIFY2(!usedBackup, "At least one request had to fall back to GitHub");
        if (forceBackup) QVERIFY2(usedBackup, "Backup was not exercised");
    }
};

QTEST_GUILESS_MAIN(UpdateTests)
#include "update_tests.moc"
