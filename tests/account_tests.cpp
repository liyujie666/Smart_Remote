#include "session.h"
#include "identity.h"
#include "directory.h"
#include "punch.h"
#include "relayserver.h"
#include "relayprotocol.h"
#include "testhub.h"
#include <QtTest>
#include <QBuffer>
#include <QCryptographicHash>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QUuid>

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
    static void loginAndroid(Hub &hub, Session &viewer)
    {
        // The test client supplies Android's metadata at login. The real Hub
        // creates the directory and both peers negotiate a real TLS channel.
        hub.login(viewer, "phone");
        auto *b = viewer.account();
        QVERIFY(!b->m_login.isEmpty());
        b->m_login["platform"] = "android";
        b->m_login["deviceType"] = "phone";
        b->m_login["canHost"] = false;
    }

private slots:
    void initTestCase() { QVERIFY(lan::initTls()); }

    void windowsWallpaper()
    {
        // Optional local check, no output image or path is logged or transmitted.
        if (!qEnvironmentVariableIsSet("SR_TEST_WALLPAPER")) QSKIP("Opt-in Windows wallpaper check");
        const auto data = Wallpapers::thumbnail(Wallpapers::primaryWallpaper());
        QVERIFY(!data.isEmpty() && data.size() <= 40960);
        QCOMPARE(Wallpapers::decode(data).size(), QSize(640, 360));
    }

    void compressedWallpaperCache()
    {
        const auto jpeg = [](QSize size, Qt::GlobalColor color) {
            QImage image(size, QImage::Format_RGB32);
            image.fill(color);
            QBuffer buffer;
            if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPEG")) return QByteArray{};
            return buffer.data();
        };
        const auto valid = jpeg({640, 360}, Qt::green);
        const auto other = jpeg({640, 360}, Qt::blue);
        const auto wrongSize = jpeg({320, 180}, Qt::green);
        QVERIFY(!valid.isEmpty() && !other.isEmpty() && !wrongSize.isEmpty());
        const QString id(64, 'b');
        const auto cached = [&](const QByteArray &advertised, const QByteArray &received) {
            Wallpapers covers;
            covers.start(QString(64, 'a'), true);
            const auto hash = QCryptographicHash::hash(advertised, QCryptographicHash::Sha256).toHex();
            covers.observe({QVariantMap{{"id", id}, {"cover", QString::fromLatin1(hash)}}});
            covers.receive(id, received);
            return covers.images().value(id);
        };
        const auto entry = cached(valid, valid);
        QCOMPARE(entry.typeId(), QMetaType::QByteArray);
        QCOMPARE(entry.toByteArray(), valid);
        QVERIFY(!cached(valid, other).isValid());
        QVERIFY(!cached(wrongSize, wrongSize).isValid());
        const auto truncated = valid.chopped(2);
        QVERIFY(!cached(truncated, truncated).isValid());
        const auto oversized = valid + QByteArray(40960, 'x') + "\xff\xd9";
        QVERIFY(!cached(oversized, oversized).isValid());
    }

    void windowsReinstall()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto file = hub.tmp.filePath("desktop.dat");
        const auto pin = hub.identity.pin();
        Profiles original(file);
        QVERIFY(original.select(pin, "campus"));
        const auto key = original.deviceKey();
        if (QUuid::fromString(QString::fromLatin1(QSysInfo::machineUniqueId())).isNull()) {
            QVERIFY(key.isEmpty());
            QSKIP("Windows has no usable machine identifier");
        }
        QVERIFY(QRegularExpression("^[a-f0-9]{64}$").match(key).hasMatch());
        QVERIFY(original.select(pin, "another") && original.deviceKey() != key);
        QVERIFY(original.select(QString(64, 'a'), "campus") && original.deviceKey() != key);
        QVERIFY(original.select(pin, "campus") && original.deviceKey() == key);

        const auto observerFile = hub.tmp.filePath("observer.dat");
        Profiles observerProfile(observerFile);
        QVERIFY(observerProfile.select(pin, "campus") && observerProfile.deviceKey() != key);
        QVERIFY(observerProfile.grant(original.id(), "desktop", original.publicKey(), true));
        Session observer(loop, 0, observerFile);
        hub.login(observer, "desktop", true);
        auto *account = observer.account();
        QTRY_VERIFY(account->online());
        {
            Session first(loop, 0, file);
            hub.login(first, "desktop");
            QTRY_COMPARE(account->devices().size(), 2);
            const auto row = account->devices().first().toMap();
            QCOMPARE(row["id"].toString(), original.id());
            QVERIFY(row["administrator"].toBool());
            QVERIFY(!row.contains("deviceKey"));
            first.account()->logout();
            QTRY_VERIFY(!account->devices().first().toMap()["online"].toBool());
        }
        // Losing the profile must rotate the credential, but not duplicate the card.
        QVERIFY(QFile::rename(file, hub.tmp.filePath("previous.dat")));
        Profiles replacement(file);
        QVERIFY(replacement.select(pin, "campus"));
        QCOMPARE(replacement.deviceKey(), key);
        QVERIFY(replacement.id() != original.id());
        Session reinstalled(loop, 0, file);
        hub.login(reinstalled, "desktop");
        QTRY_VERIFY(reinstalled.account()->online());
        QTRY_COMPARE(account->devices().first().toMap()["id"].toString(), replacement.id());
        QCOMPARE(account->devices().size(), 2);
        const auto row = account->devices().first().toMap();
        QVERIFY(!row["trusted"].toBool() && !row["administrator"].toBool());
    }

    void cardSync()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto hostPath = hub.tmp.filePath("host.dat");
        const auto prefs = hub.tmp.filePath("preferences.ini");
        const auto red = hub.tmp.filePath("red.png"), blue = hub.tmp.filePath("blue.png");
        QImage sample(903, 720, QImage::Format_RGB32);
        sample.setText("Author", "private-original-metadata");
        sample.fill(Qt::red);
        QVERIFY(sample.save(red));
        sample.fill(Qt::blue);
        QVERIFY(sample.save(blue));
        const auto data = Wallpapers::thumbnail(red);
        QVERIFY(!data.isEmpty() && !data.contains("private-original-metadata"));
        QVERIFY(Wallpapers::decode(QByteArray(40961, 'x')).isNull());
        QVERIFY(Wallpapers::decode("not an image").isNull());
        QVERIFY(Wallpapers::thumbnail("//server/share/test.jpg").isEmpty());
        Session host(loop, 0, hostPath), viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        auto *a = host.account(), *b = viewer.account();
        a->wallpapers()->configure([red] { return red; }, prefs);
        b->wallpapers()->configure([blue] { return blue; });
        hub.login(host, "Office", true);
        QTRY_VERIFY(a->online());
        const auto id = a->id(), number = a->deviceNumber();
        hub.login(viewer, "Laptop");
        QTRY_COMPARE(b->wallpapers()->images().size(), 2);
        QTRY_COMPARE(a->wallpapers()->images().size(), 2);
        const auto desktop = b->devices().first().toMap();
        QCOMPARE(desktop["platform"].toString(), "windows");
        QCOMPARE(desktop["deviceType"].toString(), "computer");
        QCOMPARE(desktop["number"].toString(), number);
        QVERIFY(desktop["system"].toString().startsWith("Windows"));
        QVERIFY(!desktop.contains("deviceKey"));
        auto image = [](Account *who, const QString &key) {
            return Wallpapers::decode(who->wallpapers()->images().value(key).toByteArray());
        };
        QVERIFY(image(a, b->id()).pixelColor(10, 10).blue() > 240);
        QVERIFY(image(b, id).pixelColor(10, 10).red() > 240);
        QSignalSpy replies(b, &Account::renameFinished);
        b->renameDevice(id, " <oops> ");
        QCOMPARE(replies.size(), 1);
        QVERIFY(!replies.first().last().toString().isEmpty());
        b->renameDevice(id, "  工位电脑  ");
        QTRY_COMPARE(a->name(), "工位电脑");
        QTRY_COMPARE(replies.size(), 2);
        QVERIFY(replies.last().last().toString().isEmpty());
        QCOMPARE(a->id(), id);
        QCOMPARE(a->deviceNumber(), number);
        QCOMPARE(Profiles(hostPath).settings()["name"].toString(), "工位电脑");
        // A different login must not see or rename this account's devices.
        Session outsider(loop, 0, hub.tmp.filePath("other.dat"));
        auto *other = outsider.account();
        other->login(hub.server(), hub.identity.pin(), "other", password, "third", true);
        QTRY_COMPARE(other->devices().size(), 1);
        QSignalSpy denied(other, &Account::renameFinished);
        other->renameDevice(id, "wrong account");
        QTRY_COMPARE(denied.size(), 1);
        QVERIFY(!denied.first().last().toString().isEmpty());
        QVERIFY(other->wallpapers()->images().isEmpty());
        QCOMPARE(a->name(), "工位电脑");
        // A wallpaper change must not be confused with a name or an identity change.
        QVERIFY(sample.save(red));
        a->wallpapers()->refresh();
        QTRY_VERIFY(!image(b, id).isNull() && image(b, id).pixelColor(10, 10).blue() > 240);
        a->logout();
        QVERIFY(a->wallpapers()->images().isEmpty());
        QTRY_VERIFY(!b->devices().first().toMap()["online"].toBool());
        b->renameDevice(id, "离线改名");
        QTRY_COMPARE(replies.size(), 3);
        QVERIFY(replies.last().last().toString().isEmpty());
        b->logout();
        hub.login(viewer, "Laptop");
        QTRY_COMPARE(b->wallpapers()->images().size(), 2);
        QCOMPARE(b->devices().first().toMap()["name"].toString(), "离线改名");
        for (const auto &key : {"deviceType", "number", "brand", "model", "system"})
            QCOMPARE(b->devices().first().toMap().value(key), desktop.value(key));
        hub.login(host, "工位电脑");
        QTRY_COMPARE(a->id(), id);
        QCOMPARE(a->name(), "离线改名");
        QCOMPARE(a->deviceNumber(), number);
        a->wallpapers()->setEnabled(false);
        QTRY_VERIFY(!b->wallpapers()->images().contains(id));
        QVERIFY(!a->wallpapers()->images().contains(id));
        Wallpapers reloaded;
        reloaded.configure([red] { return red; }, prefs);
        QVERIFY(!reloaded.enabled());
        a->wallpapers()->setEnabled(true);
        QTRY_VERIFY(b->wallpapers()->images().contains(id));
        a->logout();
        QTRY_VERIFY(!b->devices().first().toMap()["online"].toBool());
        b->remove(id);
        QTRY_COMPARE(b->devices().size(), 1);
        QVERIFY(!b->wallpapers()->images().contains(id));
    }

    void campusAddressMigration()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto file = tmp.filePath("migration.dat");
        const QString campus = "10.85.251.230:45875";
        const QString cloud = "47.93.200.196:45875";
        const QString pin = "1dee7d9580829e39dc9f1c0cf0aabe00010493105f673e2b07bdcc5489fc4c82";
        const QString user = "legacy";
        Profiles profile(file);
        QVERIFY(profile.select(pin, user));
        const auto id = profile.id();
        const auto installation = profile.installationToken();
        const QString peer(64, 'a');
        const auto key = relay::nonce();
        QVERIFY(profile.grant(peer, "home", key, true));
        auto saveOld = [&](QString server, QString fingerprint) {
            return profile.remember({{"server", server}, {"pin", fingerprint},
                                     {"user", user}, {"name", "lab"}});
        };
        QVERIFY(saveOld(campus, pin));
        Session migrated(loop, 0, file);
        auto *a = migrated.account();
        const bool stock = a->defaultServer() == cloud && a->defaultPin() == pin;
        QCOMPARE(a->server(), stock ? cloud : campus);
        QCOMPARE(a->pin(), pin);
        QCOMPARE(a->user(), user);
        QCOMPARE(a->name(), QString("lab"));
        QCOMPARE(Profiles(file).settings().value("server").toString(), campus);
        QVERIFY(a->setServer(a->server(), a->pin()));
        QVERIFY(profile.select(pin, user));
        QCOMPARE(profile.id(), id);
        QCOMPARE(profile.installationToken(), installation);
        QVERIFY(profile.trusted(peer, key, true));
        QVERIFY(a->setServer(campus, pin)); // Explicit rollback must survive restarts.
        QCOMPARE(Session(loop, 0, file).account()->server(), campus);
        QVERIFY(saveOld("other.example:45875", pin));
        QCOMPARE(Session(loop, 0, file).account()->server(), QString("other.example:45875"));
        QVERIFY(saveOld(campus, QString(64, 'b')));
        QCOMPARE(Session(loop, 0, file).account()->server(), campus);
        QCOMPARE(Session(loop, 0, file).account()->pin(), QString(64, 'b'));
    }

    void automaticLogin()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto file = hub.tmp.filePath("remember.dat");
        QString id, number, firstTicket;
        {
            Session first(loop, 0, file);
            auto *a = first.account();
            a->autoLogin();
            QVERIFY(!a->busy() && !a->canResume());
            hub.login(first, "Desktop", true);
            QTRY_VERIFY(a->online());
            id = a->id();
            number = a->deviceNumber();
            firstTicket = Profiles(file).settings()["loginTicket"].toString();
            QCOMPARE(firstTicket.size(), 64);
            QFile local(file);
            QVERIFY(local.open(QIODevice::ReadOnly));
            const auto bytes = local.readAll();
            QVERIFY(!bytes.contains(firstTicket.toLatin1()));
            const auto data = protectUserData(bytes, false);
            QVERIFY(data.contains(firstTicket.toLatin1()));
            QVERIFY(!data.contains(password.toUtf8()));
        }
        Session viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        hub.login(viewer, "Laptop");
        auto *b = viewer.account();
        QTRY_COMPARE(b->devices().size(), 2);
        b->renameDevice(id, "主机");
        QTRY_COMPARE(b->devices().first().toMap()["name"].toString(), "主机");
        Session second(loop, 0, file);
        auto *a = second.account();
        QVERIFY(a->canResume());
        a->autoLogin();
        QTRY_VERIFY(!a->busy());
        QVERIFY2(a->online(), qPrintable(a->error()));
        QCOMPARE(a->id(), id);
        QCOMPARE(a->deviceNumber(), number);
        QCOMPARE(a->name(), "主机");
        QVERIFY(!a->assistanceEnabled() && a->trustedDevices().isEmpty());
        const auto current = Profiles(file).settings()["loginTicket"].toString();
        QCOMPARE(current.size(), 64);
        QVERIFY(current != firstTicket);
        Session duplicate(loop, 0, file);
        duplicate.account()->autoLogin();
        QTRY_VERIFY(!duplicate.account()->busy());
        QVERIFY(!duplicate.account()->online() && duplicate.account()->canResume());
        QVERIFY(a->online());
        QVERIFY(Profiles(file).forgetLogin(firstTicket));
        QCOMPARE(Profiles(file).settings()["loginTicket"].toString(), current);

        // An interrupted connection must keep the grant available for retry.
        a->disconnectForRestart();
        QTRY_VERIFY(!b->devices().first().toMap()["online"].toBool());
        const auto port = hub.directory.serverPort();
        hub.directory.close();
        a->autoLogin();
        QTRY_VERIFY(!a->busy());
        QVERIFY(!a->online() && a->canResume());
        QVERIFY(hub.directory.listen(QHostAddress::LocalHost, port));
        a->autoLogin();
        QTRY_VERIFY(a->online());
        QTRY_VERIFY(b->devices().first().toMap()["online"].toBool());
        const auto backup = hub.tmp.filePath("previous.dat");
        QVERIFY(QFile::copy(file, backup));
        a->logout();
        QVERIFY(!a->online() && !a->canResume());
        QTRY_VERIFY(!b->devices().first().toMap()["online"].toBool());
        QVERIFY2(!second.notice().contains("撤销"), qPrintable(second.notice()));
        Session old(loop, 0, backup);
        QSignalSpy required(old.account(), &Account::loginRequired);
        old.account()->autoLogin();
        QTRY_COMPARE(required.size(), 1);
        QVERIFY(!old.account()->canResume() && !old.account()->online());
        QVERIFY(!Profiles(backup).settings().contains("loginTicket"));

        a->login(hub.server(), hub.identity.pin(), "campus", password, "主机", false, false);
        QTRY_VERIFY(a->online());
        a->disconnectForRestart();
        QVERIFY(!Session(loop, 0, file).account()->canResume());
    }

    void credentialsAndPin()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto file = hub.tmp.filePath("lab.dat");
        Session host(loop, 0, file);
        auto *a = host.account();
        QCOMPARE(a->server(), a->defaultServer());
        QCOMPARE(a->pin(), a->defaultPin());
        QVERIFY(!a->setServer(hub.server(), "1234"));
        QCOMPARE(a->server(), a->defaultServer());
        QVERIFY(a->setServer(hub.server(), hub.identity.pin()));
        QCOMPARE(Session(loop, 0, file).account()->server(), hub.server());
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
        host.account()->setAllowSameAccountControl(false);
        hub.login(host, "实验室电脑", true);
        QTRY_VERIFY(!host.account()->busy());
        QVERIFY2(host.account()->online(), qPrintable(host.account()->error()));
        hub.login(viewer, "笔记本");
        QTRY_COMPARE(viewer.account()->devices().size(), 2);
        QCOMPARE(viewer.account()->devices().first().toMap()["id"].toString(), host.account()->id());
        QCOMPARE(viewer.account()->devices().last().toMap()["id"].toString(), viewer.account()->id());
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
        QVERIFY(!host.m_control.active() && !viewer.m_control.active());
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
        const bool split = udp && !lanAvailable;
        QCOMPARE(host.m_control.active(), split);
        QCOMPARE(viewer.m_control.active(), split);
        QCOMPARE(host.m_video.active(), split);
        QCOMPARE(viewer.m_video.active(), split);
        if (split) {
            QCOMPARE(host.m_video.stats().backups, 1); // oversized picture
            QTRY_VERIFY(host.canSendFrame());
            host.sendFrame(QByteArray(32768, 'N'));
            QTRY_COMPARE(frames.size(), 2);
            QCOMPARE(frames.back().first().toByteArray(), QByteArray(32768, 'N'));
            QVERIFY(host.m_video.stats().data > 0);
            viewer.frameDecoded();
            QTRY_COMPARE(host.m_host.stream().pendingCount(), 0);
            QSignalSpy releases(&host, &Session::releaseRequested);
            viewer.sendInput({wire::Input::KeyDown, 65});
            viewer.sendInput({wire::Input::KeyUp, 65});
            viewer.releaseInput();
            QTRY_COMPARE(inputs.size(), 3);
            QTRY_COMPARE(releases.size(), 1);
            QTRY_COMPARE(viewer.m_control.pending(), 0);
            host.desktopState(true, false);
            QTRY_VERIFY(viewer.remoteLocked());
            viewer.sendInput({wire::Input::KeyDown, 66});
            host.desktopState(false, false);
            QTRY_VERIFY(!viewer.remoteLocked());
            viewer.sendInput({wire::Input::Move, 0, 62, 85});
            QTRY_COMPARE(inputs.size(), 4);
            QCOMPARE(inputs.last().first().value<wire::Input>().x, 62);
            QTRY_COMPARE(viewer.m_control.pending(), 0);

            // Disable just the independent input receiver. The same events
            // and their acknowledgements must now traverse actual session TLS.
            QVERIFY(QObject::disconnect(host.controlTransport(), &Punch::controlDatagram,
                                        &host.m_control, nullptr));
            QSignalSpy fallback(&viewer.m_control, &ControlChannel::fallback);
            QSignalSpy acknowledged(&host.m_control, &ControlChannel::fallback);
            viewer.sendInput({wire::Input::KeyDown, 67});
            viewer.sendInput({wire::Input::KeyUp, 67});
            QTRY_COMPARE(inputs.size(), 6);
            QTRY_COMPARE(viewer.m_control.pending(), 0);
            QVERIFY(fallback.size() && acknowledged.size());
            QCOMPARE(inputs.at(4).first().value<wire::Input>().action, wire::Input::KeyDown);
            QCOMPARE(inputs.at(5).first().value<wire::Input>().action, wire::Input::KeyUp);
        }
        viewer.account()->logout();
        QTRY_COMPARE(host.state(), Session::Idle);
        QTRY_VERIFY([&] {
            for (const auto &v : host.account()->devices())
                if (!v.toMap()["online"].toBool()) return true;
            return false;
        }());
    }

    void sameAccountAutoControl_data() { routes_data(); }

    void sameAccountAutoControl()
    {
        QFETCH(bool, lanAvailable);
        QFETCH(bool, udp);
        QFETCH(QString, route);
        Hub hub;
        QVERIFY(hub.start(udp));
        Session first(lanAvailable ? loop : QList<lan::Endpoint>{}, 0, hub.tmp.filePath("first.dat"));
        Session second(lanAvailable ? loop : QList<lan::Endpoint>{}, 0, hub.tmp.filePath("second.dat"));
        hub.login(first, "desktop", true);
        QTRY_VERIFY(first.account()->online());
        hub.login(second, "laptop");
        QTRY_COMPARE(first.account()->devices().size(), 2);
        QTRY_COMPARE(second.account()->devices().size(), 2);
        auto connectAndStop = [&](Session &host, Session &viewer) {
            QVERIFY(host.account()->allowSameAccountControl());
            bool prompted = false;
            QObject watch;
            connect(&host, &Session::stateChanged, &watch, [&] {
                if (host.state() == Session::Authorizing) prompted = true;
            });
            viewer.account()->call(host.account()->id());
            QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Viewing, 15000);
            QVERIFY(!prompted);
            QCOMPARE(host.state(), Session::Sharing);
            QCOMPARE(host.routeLabel(), route);
            QVERIFY(host.autoGranted() && !host.trustedPeer() && !viewer.autoGranted());
            QVERIFY(host.account()->trustedDevices().isEmpty());
            QVERIFY(viewer.controlAllowed() && !viewer.audioAllowed());
            QSignalSpy inputs(&host, &Session::inputReceived);
            viewer.sendInput({wire::Input::Move, 0, 64, 128});
            QTRY_COMPARE(inputs.size(), 1);
            viewer.stop();
            QTRY_COMPARE(host.state(), Session::Idle);
            QVERIFY(!host.autoGranted());
        };
        connectAndStop(first, second);
        connectAndStop(second, first);
    }

    void legacyConsent_data()
    {
        QTest::addColumn<bool>("keepOther");
        QTest::addColumn<QJsonValue>("preference");
        QTest::addColumn<bool>("allow");
        QTest::newRow("last-grant-deleted") << false << QJsonValue(QJsonValue::Undefined) << false;
        QTest::newRow("other-grant-remains") << true << QJsonValue(QJsonValue::Undefined) << false;
        QTest::newRow("explicit-enabled") << true << QJsonValue(true) << true;
        QTest::newRow("explicit-disabled") << true << QJsonValue(false) << false;
        QTest::newRow("malformed") << false << QJsonValue("true") << false;
    }

    void legacyConsent()
    {
        QFETCH(bool, keepOther);
        QFETCH(QJsonValue, preference);
        QFETCH(bool, allow);
        QTemporaryDir tmp;
        const auto path = tmp.filePath("host.dat");
        const QString pin(64, 'a'), other(64, 'b'), deleted(64, 'c');
        const auto key = relay::nonce();
        const QJsonObject grant{{"name", "saved"}, {"pub", QString::fromLatin1(key.toHex())},
                                 {"administrator", true}};
        QJsonObject grants;
        if (keepOther) grants[pin + "/lab"] = QJsonObject{{other, grant}};
        const QJsonObject settings{{"user", "lab"}, {"loginTicket", QString(64, 'f')}};
        QJsonObject old{{"seed", QString::fromLatin1(relay::nonce().toHex())},
                        {"grants", grants}, {"settings", settings}};
        old.insert("allowSameAccountControl", preference);
        const auto bytes = protectUserData(QJsonDocument(old).toJson(), true);
        QVERIFY(!bytes.isEmpty());
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();

        Profiles profile(path);
        QCOMPARE(profile.allowSameAccountControl(), allow); // before sign-in
        QVERIFY(profile.select(pin, "lab"));
        const auto id = profile.id();
        QVERIFY(!profile.trusted(deleted));
        QCOMPARE(profile.trusted(other, key, true), keepOther);
        QCOMPARE(profile.grants(false).size(), int(keepOther));
        QVERIFY(profile.setDevicePinned(other, true)); // unrelated locked write
        Profiles reopened(path);
        QVERIFY(reopened.select(pin, "lab"));
        QCOMPARE(reopened.allowSameAccountControl(), allow);
        QCOMPARE(reopened.id(), id);
        QCOMPARE(reopened.settings(), settings);
        QCOMPARE(reopened.trusted(other, key, true), keepOther);
        QVERIFY(reopened.select(pin, "elsewhere"));
        QVERIFY(!reopened.trusted(other));
        QCOMPARE(reopened.allowSameAccountControl(), allow);
        QVERIFY(reopened.setAllowSameAccountControl(true));
        QVERIFY(Profiles(path).allowSameAccountControl());
    }

    void firstTrustChangeKeepsDefault()
    {
        QTemporaryDir tmp;
        const QString pin(64, 'a'), peer(64, 'd');
        for (bool grant : {false, true}) {
            const auto path = tmp.filePath(grant ? "grant.dat" : "revoke.dat");
            Profiles profile(path);
            QVERIFY(profile.allowSameAccountControl());
            QVERIFY(profile.select(pin, "lab"));
            QVERIFY(profile.allowSameAccountControl());
            QFile saved(path);
            QVERIFY(saved.open(QIODevice::ReadOnly));
            const auto initial = QJsonDocument::fromJson(protectUserData(saved.readAll(), false)).object();
            saved.close();
            QCOMPARE(initial.value("allowSameAccountControl"), QJsonValue(true));
            if (grant) QVERIFY(profile.grant(peer, "laptop", relay::nonce(), false));
            else QVERIFY(profile.revoke(peer, false));
            Profiles reopened(path);
            QVERIFY(reopened.select(pin, "lab"));
            QVERIFY(reopened.allowSameAccountControl());
            QCOMPARE(reopened.trusted(peer), grant);
            QCOMPARE(reopened.requiresConfirmation(peer), !grant);
        }
    }

    void sameAccountPreferenceAndRevocation()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto file = hub.tmp.filePath("host.dat");
        Session host(loop, 0, file), viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        auto *a = host.account(), *b = viewer.account();
        a->setAllowSameAccountControl(false); // May be configured before first sign-in.
        QVERIFY(!Profiles(file).allowSameAccountControl());
        hub.login(host, "lab", true);
        QTRY_VERIFY(a->online());
        hub.login(viewer, "home");
        QTRY_COMPARE(b->devices().size(), 2);
        QVERIFY(!a->allowSameAccountControl() && b->allowSameAccountControl());
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!viewer.controlAllowed() && !host.autoGranted());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        a->call(b->id());
        QTRY_COMPARE(host.state(), Session::Viewing);
        QVERIFY(viewer.autoGranted());
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        a->setAllowSameAccountControl(true);
        // Even the same two devices must use the consent screen via a code.
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        b->assist(a->deviceNumber(), a->verificationCode());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!host.autoGranted() && a->assistanceSession());
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        a->setAssistance(false);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.autoGranted());
        host.revokePeer();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(a->allowSameAccountControl() && a->trustedDevices().isEmpty());
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true, false, true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer() && !host.autoGranted());
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer() && !host.autoGranted());
        a->revoke(b->id());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        a->setAllowSameAccountControl(false);
        a->logout();
        Session reopened(loop, 0, file);
        QVERIFY(!reopened.account()->allowSameAccountControl());
    }

    void punchViewOnly()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host({}, 0, hub.tmp.filePath("host.dat"));
        Session viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        host.account()->setAllowSameAccountControl(false);
        hub.login(host, "lab", true);
        QTRY_VERIFY(host.account()->online());
        hub.login(viewer, "home");
        QTRY_COMPARE(viewer.account()->devices().size(), 2);
        viewer.account()->call(host.account()->id());
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 13000);
        QTRY_COMPARE(viewer.state(), Session::Waiting);
        QVERIFY(host.controlTransport() && viewer.controlTransport());
        QSignalSpy inputs(&host, &Session::inputReceived);
        host.approve(false);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!viewer.controlAllowed() && !host.m_control.active() && !viewer.m_control.active());
        viewer.sendInput({wire::Input::KeyDown, 65});
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QVERIFY(host.m_video.active() && viewer.m_video.active());
        host.sendFrame("view only");
        QTRY_COMPARE(frames.size(), 1);
        QVERIFY(host.m_video.stats().data > 0);
        // Leave one normal decode outstanding. A missing second frame must
        // be fenced by the lock without ACKing past that older decode.
        QVERIFY(QObject::disconnect(viewer.controlTransport(), &Punch::videoDatagram, nullptr, nullptr));
        QTRY_VERIFY(host.canSendFrame());
        host.sendFrame("old desktop");
        host.desktopState(true, false);
        QTRY_VERIFY(viewer.remoteLocked());
        QCOMPARE(frames.size(), 1);
        QCOMPARE(host.m_host.stream().pendingCount(), 2);
        viewer.frameDecoded();
        QTRY_COMPARE(host.m_host.stream().pendingCount(), 0);
        host.desktopState(false, false);
        QTRY_VERIFY(!viewer.remoteLocked());
        // With V datagrams still blocked this must use the reliable backup.
        QTRY_VERIFY(host.canSendFrame());
        host.sendFrame("new desktop");
        QTRY_COMPARE(frames.size(), 2);
        QCOMPARE(frames.back().first().toByteArray(), QByteArray("new desktop"));
        QCOMPARE(host.m_video.stats().backups, 1);
        viewer.frameDecoded();
        QTRY_COMPARE(host.m_host.stream().pendingCount(), 0);
        QVERIFY(inputs.isEmpty());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void assistanceRoutes_data() { routes_data(); }

    void assistanceRoutes()
    {
        QFETCH(bool, lanAvailable);
        QFETCH(bool, udp);
        QFETCH(QString, route);
        Hub hub;
        QVERIFY(hub.start(udp));
        Session host(lanAvailable ? loop : QList<lan::Endpoint>{}, 0, hub.tmp.filePath("host.dat"));
        Session viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        auto *a = host.account(), *b = viewer.account();
        hub.login(host, "被协助方", true);
        b->login(hub.server(), hub.identity.pin(), "other", password, "伙伴", true);
        QTRY_COMPARE(a->devices().size(), 1);
        QTRY_COMPARE(b->devices().size(), 1);
        QVERIFY(!a->assistanceEnabled());
        QCOMPARE(a->deviceNumber().size(), 9);
        QVERIFY(a->deviceNumber() != b->deviceNumber());
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        const auto code = a->verificationCode();
        b->assist(a->deviceNumber(), code);
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 15000);
        QTRY_COMPARE(viewer.state(), Session::Waiting);
        QVERIFY(a->assistanceSession() && b->assistanceSession());
        QVERIFY(a->verificationCode().isEmpty() && !host.trustedPeer());
        QCOMPARE(host.routeLabel(), route);
        QCOMPARE(viewer.routeLabel(), route);
        QTRY_VERIFY(a->devices().first().toMap()["busy"].toBool());
        host.approve(true, false, true);
        QCOMPARE(host.state(), Session::Authorizing);
        host.approve(udp);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(viewer.controlAllowed(), udp);
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy input(&host, &Session::inputReceived);
        host.sendFrame("assistance");
        QTRY_COMPARE(frames.size(), 1);
        viewer.sendInput({wire::Input::Move, 0, 10, 20});
        if (udp) QTRY_COMPARE(input.size(), 1);
        else QCOMPARE(input.size(), 0);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        QVERIFY(a->verificationCode() != code);
        b->assist(a->deviceNumber(), code);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!b->error().isEmpty());
        QCOMPARE(host.state(), Session::Idle);
        QCOMPARE(a->trustedDevices().size(), 0);
    }

    void deviceNumberRotationLockoutAndExpiry()
    {
        Hub hub;
        hub.directory.retryDelayMs = 1600;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.tmp.filePath("host.dat"));
        Session viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        auto *a = host.account(), *b = viewer.account();
        hub.login(host, "host", true);
        QTRY_VERIFY(a->online());
        const auto number = a->deviceNumber();
        a->logout();
        a->login(hub.server(), hub.identity.pin(), "someone", password, "new name", true);
        QTRY_VERIFY(a->online());
        QCOMPARE(a->deviceNumber(), number);
        hub.login(viewer, "viewer");
        QTRY_VERIFY(b->online());
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        auto old = a->verificationCode();
        a->refreshCode();
        QTRY_COMPARE(a->verificationCode().size(), 6);
        QVERIFY(old != a->verificationCode());
        for (int i = 0; i < 5; ++i) {
            b->assist(number, old);
            QTRY_COMPARE(viewer.state(), Session::Idle);
            QCOMPARE(host.state(), Session::Idle);
        }
        QTRY_VERIFY(a->coolingDown());
        QVERIFY(a->verificationCode().isEmpty());
        a->setAssistance(false);
        a->setAssistance(true);
        QTRY_VERIFY(a->coolingDown());
        QTRY_COMPARE(a->verificationCode().size(), 6);
        hub.directory.codeLifetimeMs = 1100;
        a->refreshCode();
        QTRY_COMPARE(a->verificationCode().size(), 6);
        old = a->verificationCode();
        QTRY_VERIFY(!a->verificationCode().isEmpty() && a->verificationCode() != old);
        a->setAssistance(false);
        QVERIFY(a->verificationCode().isEmpty());
        for (int i = 0; i < 8; ++i) {
            b->assist(number, old);
            QTRY_COMPARE(viewer.state(), Session::Idle);
        }
        QVERIFY(b->error().contains("频繁"));
        QCOMPARE(host.state(), Session::Idle);
    }

    void singleUseOfferAndManualPresence()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.tmp.filePath("host.dat"));
        Session first(loop, 0, hub.tmp.filePath("first.dat"));
        Session second(loop, 0, hub.tmp.filePath("second.dat"));
        auto *a = host.account(), *b = first.account(), *c = second.account();
        hub.login(host, "host", true);
        QTRY_VERIFY(a->online());
        hub.login(first, "viewer");
        c->login(hub.server(), hub.identity.pin(), "other", password, "partner", true);
        QTRY_COMPARE(b->devices().size(), 2);
        QTRY_VERIFY(c->online());
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        const auto initial = a->verificationCode();
        host.host("127.0.0.1");
        QTRY_VERIFY(b->devices().first().toMap()["busy"].toBool());
        QCOMPARE(b->devices().first().toMap()["id"].toString(), a->id());
        QVERIFY(a->verificationCode().isEmpty());
        host.stop();
        QTRY_VERIFY(!b->devices().first().toMap()["busy"].toBool());
        QTRY_COMPARE(a->verificationCode().size(), 6);
        const auto code = a->verificationCode();
        QVERIFY(code != initial);
        b->assist(a->deviceNumber(), code);
        c->assist(a->deviceNumber(), code);
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QTRY_VERIFY((first.state() == Session::Waiting && second.state() == Session::Idle) ||
                    (second.state() == Session::Waiting && first.state() == Session::Idle));
        QVERIFY(a->verificationCode().isEmpty());
        host.reject();
        QTRY_COMPARE(first.state(), Session::Idle);
        QTRY_COMPARE(second.state(), Session::Idle);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        QVERIFY(a->verificationCode() != code);
    }

    void multipleControllers()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.tmp.filePath("h.dat")), first(loop, 0, hub.tmp.filePath("a.dat")),
                second(loop, 0, hub.tmp.filePath("b.dat")), third(loop, 0, hub.tmp.filePath("c.dat"));
        hub.login(host, "host", true);
        QTRY_VERIFY(host.account()->online());
        const auto id = host.account()->id();
        const auto start = [&](Session &s, QString name, int before) {
            hub.login(s, name);
            auto available = [&] {
                for (const auto &entry : s.account()->devices()) {
                    const auto row = entry.toMap();
                    if (row["id"] == id && !row["busy"].toBool() &&
                        row["controllers"].toInt() == before) return true;
                }
                return false;
            };
            QTRY_VERIFY(available());
            s.account()->call(id);
            QTRY_COMPARE(s.state(), Session::Viewing);
            QCOMPARE(host.controllerCount(), before + 1);
        };
        start(first, "first", 0);
        start(second, "second", 1);
        start(third, "third", 2);
        QCOMPARE(host.controllers().size(), 3);
        auto *b = host.m_others.at(0);
        QSignalSpy firstInput(&host, &Session::inputReceived), secondInput(b, &Session::inputReceived);
        QSignalSpy secondRelease(b, &Session::releaseRequested);
        using I = wire::Input;
        first.sendInput({I::KeyDown, 17});
        QTRY_COMPARE(firstInput.size(), 1);
        // No mixing held modifiers and another user's keys or pointer, even
        // once a normal typing turn would have elapsed.
        QTest::qWait(750);
        second.sendInput({I::KeyDown, 65});
        second.sendInput({I::Move, 0, 11, 22});
        second.releaseInput();
        QTRY_VERIFY(!secondRelease.isEmpty());
        QVERIFY(secondInput.isEmpty());
        first.sendInput({I::KeyUp, 17});
        QTRY_COMPARE(firstInput.size(), 2);
        QTest::qWait(750);
        second.sendInput({I::Down, 1, 12, 34});
        QTRY_COMPARE(secondInput.size(), 1);
        first.sendInput({I::KeyDown, 17});
        first.sendInput({I::Move, 0, 50, 60});
        QTest::qWait(100);
        QCOMPARE(firstInput.size(), 2);
        host.desktopState(true, false);
        QTRY_VERIFY(first.remoteLocked() && second.remoteLocked() && third.remoteLocked());
        QVERIFY(!host.m_owner);
        host.desktopState(false, false);
        QTRY_VERIFY(!first.remoteLocked() && !second.remoteLocked() && !third.remoteLocked());
        const auto removed = host.controllers().at(1).toMap()["id"].toString();
        host.disconnectController(removed, true);
        QTRY_COMPARE(second.state(), Session::Idle);
        QCOMPARE(first.state(), Session::Viewing);
        QCOMPARE(third.state(), Session::Viewing);
        QCOMPARE(host.controllerCount(), 2);
        host.disconnectController(removed);
        QCOMPARE(host.controllerCount(), 2);
        first.stop();
        QTRY_COMPARE(host.controllerCount(), 1);
        QCOMPARE(host.state(), Session::Sharing);
        QVERIFY(host.controlAllowed());
        QTRY_COMPARE(third.account()->peerControllers(), 1);
        second.account()->call(id);
        QTRY_VERIFY(host.pendingController());
        const auto pending = host.controllers().last().toMap()["id"].toString();
        host.approveController(pending);
        QTRY_COMPARE(second.state(), Session::Viewing);
        QCOMPARE(host.controllerCount(), 2);
        QVERIFY(!host.requestExit());
        QVERIFY(host.confirmExit());
        QTRY_COMPARE(second.state(), Session::Idle);
        QTRY_COMPARE(third.state(), Session::Idle);
        QCOMPARE(host.state(), Session::Idle);
    }

    void lockedDesktopLoginAndPresence()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.tmp.filePath("host.dat")), viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        auto *a = host.account(), *b = viewer.account();
        hub.login(host, "host", true);
        QTRY_VERIFY(a->online());
        const auto id = a->id();
        hub.login(viewer, "viewer");
        QTRY_COMPARE(b->devices().size(), 2);
        const auto peer = [&] { return b->devices().first().toMap(); };
        QCOMPARE(peer()["id"].toString(), id);
        a->disconnectForRestart();
        QTRY_VERIFY(!peer()["online"].toBool());
        host.desktopState(true, false);
        QVERIFY(a->canResume());
        a->autoLogin();
        QTRY_COMPARE(a->id(), id);
        QTRY_VERIFY(peer()["online"].toBool());
        QVERIFY(!peer()["busy"].toBool());
        b->call(id);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.desktopLocked() && host.autoGranted() && !viewer.audioAllowed());
        QTRY_VERIFY(viewer.remoteLocked());
        QVERIFY(viewer.controlAllowed() && !viewer.canSwitchDisplay());
        QTRY_COMPARE(peer()["controllers"].toInt(), 1);
        QVERIFY(!peer()["busy"].toBool()); // another authorized account device may join

        // Only synthetic bytes and Qt signals, no system lock or native input.
        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy releases(&host, &Session::releaseRequested);
        QSignalSpy frames(&viewer, &Session::frameReceived);
        host.sendFrame("private");
        viewer.sendInput({wire::Input::Move, 0, 10, 20});
        viewer.releaseInput(); // ordered after the mouse event on the same socket
        QTRY_VERIFY(!releases.isEmpty());
        QVERIFY(inputs.isEmpty() && frames.isEmpty());
        host.desktopState(false, false);
        QCOMPARE(host.state(), Session::Sharing);
        QTRY_VERIFY(!viewer.remoteLocked());
        host.sendFrame("public");
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(frames.first().first().toByteArray(), QByteArray("public"));
        viewer.frameDecoded();
        viewer.sendInput({wire::Input::Move, 0, 30, 40});
        QTRY_COMPARE(inputs.size(), 1);
        QCOMPARE(inputs.first().first().value<wire::Input>().x, 30);

        host.desktopState(true, false);
        QCOMPARE(host.state(), Session::Sharing);
        host.desktopState(false, true);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(host.state(), Session::Idle);
        QVERIFY(a->online());
        QTRY_VERIFY(peer()["busy"].toBool());
        b->call(id);
        QTRY_VERIFY(b->error().contains("忙"));
        QCOMPARE(host.state(), Session::Idle);
        host.desktopState(true, false);
        QTRY_VERIFY(!peer()["busy"].toBool());
        b->call(id);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }

    void lockedDesktopRejectsConsentAndAssistance()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.tmp.filePath("host.dat")), viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        Session guest(loop, 0, hub.tmp.filePath("guest.dat"));
        auto *a = host.account(), *b = viewer.account(), *c = guest.account();
        a->setAllowSameAccountControl(false);
        hub.login(host, "host", true);
        QTRY_VERIFY(a->online());
        hub.login(viewer, "viewer");
        c->login(hub.server(), hub.identity.pin(), "other", password, "guest", true);
        QTRY_COMPARE(b->devices().size(), 2);
        QTRY_VERIFY(c->online());
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        const auto code = a->verificationCode();
        host.desktopState(true, false);
        a->setAssistance(true);
        a->refreshCode();
        QVERIFY(!a->assistanceEnabled() && a->verificationCode().isEmpty());
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY2(viewer.notice().contains("锁屏"), qPrintable(viewer.notice()));
        QCOMPARE(host.state(), Session::Idle);
        c->assist(a->deviceNumber(), code);
        QTRY_COMPARE(guest.state(), Session::Idle);
        QVERIFY(!c->error().isEmpty() && !c->error().contains("锁屏"));
        QCOMPARE(host.state(), Session::Idle);
        host.desktopState(false, false);
        QVERIFY(!a->assistanceEnabled() && a->verificationCode().isEmpty());
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.desktopState(true, false);
        host.approve(true, false, true);
        QCOMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(a->trustedDevices().isEmpty());

        host.desktopState(false, false);
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        host.desktopState(true, false);
        QCOMPARE(host.state(), Session::Sharing);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        b->call(a->id()); // one-time consent did not become persistent
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.notice().contains("锁屏"));
    }

    void lockedAdministratorRechecksAuthorization()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto path = hub.tmp.filePath("host.dat");
        Session host(loop, 0, path), viewer(loop, 0, hub.tmp.filePath("phone.dat"));
        host.setElevated(true);
        auto *a = host.account(), *b = viewer.account();
        hub.login(host, "host", true);
        QTRY_VERIFY(a->online());
        loginAndroid(hub, viewer);
        QTRY_COMPARE(b->devices().size(), 2);
        QTRY_COMPARE(a->devices().size(), 2);
        host.desktopState(true, false);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.autoGranted() && !host.trustedPeer() && !viewer.audioAllowed());
        host.revokePeer();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.notice().contains("锁屏"));

        Profiles saved(path);
        QVERIFY(saved.select(hub.identity.pin(), "campus"));
        const auto key = b->m_profiles.publicKey();
        QVERIFY(saved.grant(b->id(), "phone", key, false));
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(viewer.notice().contains("锁屏")); // no upgrade from ordinary trust
        a->setAllowSameAccountControl(false);
        QVERIFY(saved.grant(b->id(), "phone", key, true));
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer() && !host.autoGranted());
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(saved.grant(b->id(), "phone", relay::nonce(), true));
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(host.notice().contains("身份验证失败"));

        // Revoke after introduction but before the TLS route commits.
        QVERIFY(saved.grant(b->id(), "phone", key, true));
        bool revoked = false, admitted = false;
        QObject watch;
        connect(&host, &Session::stateChanged, &watch, [&] {
            if (host.state() == Session::Connecting) revoked = saved.revoke(b->id(), false);
            if (host.state() == Session::Authorizing || host.state() == Session::Sharing) admitted = true;
        });
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(revoked && !admitted);
        QCOMPARE(host.state(), Session::Idle);
    }

    void androidAdminRequiresLiveDirectoryRole()
    {
        QTemporaryDir tmp;
        Session host(loop, 0, tmp.filePath("host.dat"));
        host.setElevated(true);
        auto *a = host.account();
        a->m_host = true;
        a->m_id = QString(64, 'a');
        a->m_peerId = QString(64, 'b');
        a->m_peerKey = relay::nonce();
        const QVariantMap phone{{"id", a->m_peerId}, {"online", true},
                                {"platform", "android"}, {"canHost", false}};
        a->m_devices = {phone};
        QVERIFY(a->canAutoGrant());
        a->m_assist = true;
        QVERIFY(!a->canAutoGrant());
        a->m_assist = false;
        const QVariantMap legacy{{"id", a->m_peerId}, {"name", "Android"}, {"online", true}};
        a->m_devices = {legacy};
        QVERIFY(!a->canAutoGrant());
        const auto replace = [&](const QString &key, const QVariant &value) {
            auto row = phone;
            if (value.isValid()) row[key] = value;
            else row.remove(key);
            a->m_devices = {row};
            return a->canAutoGrant();
        };
        QVERIFY(!replace("id", QString(64, 'c')));
        QVERIFY(!replace("id", a->m_peerId.toLatin1()));
        QVERIFY(!replace("online", {}));
        QVERIFY(!replace("online", false));
        QVERIFY(!replace("online", QString("true")));
        QVERIFY(!replace("platform", "windows"));
        QVERIFY(!replace("platform", QByteArray("android")));
        QVERIFY(!replace("platform", {}));
        QVERIFY(!replace("canHost", {}));
        QVERIFY(!replace("canHost", true));
        QVERIFY(!replace("canHost", 0));
        QVERIFY(!replace("canHost", QString("false")));
        // Ordinary same-account mode still supports older directories.
        a->m_devices = {legacy};
        host.setElevated(false);
        QVERIFY(a->canAutoGrant());
    }

    void androidAdminFirstCallAndRevocation()
    {
        Hub hub;
        QVERIFY(hub.start());
        const auto path = hub.tmp.filePath("host.dat");
        Session host(loop, 0, path), viewer(loop, 0, hub.tmp.filePath("phone.dat"));
        host.setElevated(true);
        auto *a = host.account(), *b = viewer.account();
        hub.login(host, "host", true);
        QTRY_VERIFY(a->online());
        loginAndroid(hub, viewer);
        QTRY_COMPARE(a->devices().size(), 2);
        QTRY_COMPARE(b->devices().size(), 2);
        QVERIFY(a->allowSameAccountControl() && a->trustedDevices().isEmpty());
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.autoGranted() && !host.trustedPeer());
        QVERIFY(viewer.controlAllowed() && !viewer.audioAllowed());
        a->setAllowSameAccountControl(false);
        QCOMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(!Profiles(path).allowSameAccountControl());
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);

        a->setAllowSameAccountControl(true);
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        b->assist(a->deviceNumber(), a->verificationCode());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!host.autoGranted() && !host.trustedPeer());
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        a->setAssistance(false);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.autoGranted());
        host.revokePeer();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        Profiles saved(path);
        QVERIFY(saved.select(hub.identity.pin(), "campus"));
        QVERIFY(saved.requiresConfirmation(b->id()) && !saved.trusted(b->id()));
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);

        // Ordinary trust must never silently upgrade to an administrator grant.
        host.setElevated(false);
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true, false, true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        host.setElevated(true);
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!host.trustedPeer() && !host.autoGranted());
        host.approve(true, false, false, true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer() && !host.autoGranted());
        a->setAllowSameAccountControl(false);
        QCOMPARE(host.state(), Session::Sharing);
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer() && !host.autoGranted());
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }

    void adminTrustIsExplicitAndNeverAppliesToAssistance()
    {
        Hub hub;
        QVERIFY(hub.start());
        Session host(loop, 0, hub.tmp.filePath("host.dat"));
        Session viewer(loop, 0, hub.tmp.filePath("viewer.dat"));
        auto *a = host.account(), *b = viewer.account();
        hub.login(host, "lab", true);
        QTRY_VERIFY(a->online());
        hub.login(viewer, "personal");
        QTRY_COMPARE(b->devices().size(), 2);
        host.setElevated(true);
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true, false, true);
        QCOMPARE(host.state(), Session::Authorizing);
        host.approve(true, false, false, true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(a->trustedDevices().first().toMap()["administrator"].toBool());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        b->call(a->id());
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer() && !viewer.audioAllowed());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        a->setAssistance(true);
        QTRY_COMPARE(a->verificationCode().size(), 6);
        b->assist(a->deviceNumber(), a->verificationCode());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!host.trustedPeer());
        host.approve(true, false, false, true);
        QCOMPARE(host.state(), Session::Authorizing);
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
        a->revoke(b->id());
        QCOMPARE(a->trustedDevices().size(), 0);
        b->call(a->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.reject();
        QTRY_COMPARE(viewer.state(), Session::Idle);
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
            host.account()->setAllowSameAccountControl(false);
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
