#include "updater.h"
#include "session.h"
#include "testupdates.h"
#include <QStandardPaths>
#include <QtTest>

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
        QVERIFY(updates::trustedUrl(QUrl("https://github.com/liyujie666/Smart_Remote/releases/download/v1.0.0/file")));
        QVERIFY(updates::trustedUrl(QUrl("https://release-assets.githubusercontent.com/asset?x=1")));
        for (auto url : {"http://release-assets.githubusercontent.com/a", "https://github.com/other/repo/",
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
        QCOMPARE(network.requests.first(), QUrl("https://github.com/liyujie666/Smart_Remote/releases/latest/download/SmartRemote-Windows-x64.json"));
        updater.cancel();
        QCoreApplication::processEvents();
        QCOMPARE(updater.phase(), Updater::Idle);
        network.status = 404;
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QVERIFY(updater.error().contains("GitHub"));
        network.status = 200;
        network.body = QByteArray(32769, 'x');
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Failed);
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
            updater.download();
            QTRY_COMPARE(updater.phase(), Updater::Failed);
            QVERIFY(!QFile::exists(updater.m_file.fileName()));
        }
    }

    void publicRelease()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_PUBLIC_VERSION")) QSKIP("Optional live GitHub check");
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        Updater updater(session);
        connect(updater.m_network, &QNetworkAccessManager::finished, this, [](QNetworkReply *reply) {
            qInfo() << reply->url().host() << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()
                    << reply->error();
        });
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
    }
};

QTEST_GUILESS_MAIN(UpdateTests)
#include "update_tests.moc"
