#include "directory.h"
#include "identity.h"
#include "punch.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include <QNetworkProxy>
#include <QtTest>
#include <QSqlQuery>
#include <QSqlDatabase>

namespace {
struct Hub {
    RelayServer relay{QByteArray{}};
    PunchServer punch;
    Directory directory{relay, punch};
    Hub() { directory.registrationOpen = true; }
    bool start(const Identity &id, const QString &file)
    {
        if (!directory.setup(file, id.certificate, id.key)) return false;
        // These tests exchange signalling only. The account integration tests
        // reserve the matching UDP port and exercise the rendezvous itself.
        if (relay.listen(QHostAddress::LocalHost, 0) && directory.listen(QHostAddress::LocalHost, 0))
            return true;
        qWarning() << "TCP listen failed" << relay.errorString() << directory.errorString();
        return false;
    }
};

QString randomHex() { return QString::fromLatin1(relay::nonce().toHex()); }

QJsonObject login(QString user, bool create)
{
    return {{"op", "login"}, {"user", user}, {"password", "temporary-test-only"},
            {"name", "设备 A"}, {"create", create}, {"token", randomHex()}, {"pub", randomHex()}};
}

class Client : public QSslSocket {
    QList<QJsonObject> inbox;
public:
    bool dial(Hub &hub, const Identity &id)
    {
        connect(this, &QSslSocket::readyRead, this, [this] {
            while (canReadLine()) inbox.append(QJsonDocument::fromJson(readLine()).object());
        });
        setProxy(QNetworkProxy::NoProxy);
        setPeerVerifyMode(QSslSocket::VerifyNone);
        setProtocol(QSsl::TlsV1_3);
        connectToHostEncrypted("127.0.0.1", hub.directory.serverPort());
        return QTest::qWaitFor([this] { return isEncrypted(); }, 5000)
            && peerCertificate() == id.certificate;
    }

    void send(const QJsonObject &msg) { write(QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n'); }

    QJsonObject next()
    {
        if (!QTest::qWaitFor([this] { return !inbox.isEmpty() || state() == UnconnectedState; }, 5000)
            || inbox.isEmpty()) return {};
        return inbox.takeFirst();
    }

    QString op() { return next()["op"].toString(); }

    QString signIn(Hub &hub, const Identity &id, const QJsonObject &request)
    {
        if (!dial(hub, id)) return {};
        send(request);
        const auto reply = next();
        if (reply["op"] != "welcome") return {};
        return reply["id"].toString();
    }
};
}

class DirectoryTests final : public QObject {
    Q_OBJECT
    QTemporaryDir tmp;
    Identity identity;
private slots:
    void initTestCase()
    {
        QVERIFY(tmp.isValid());
        QVERIFY(QSslSocket::activeBackend() == "openssl" || QSslSocket::setActiveBackend("openssl"));
        QVERIFY(identity.open(tmp.filePath("identity.pem")));
    }

    void databaseLocksPersistsAndRejectsCorruption()
    {
        const auto path = tmp.filePath("accounts.json");
        auto request = login("Test_User", true);
        QString storedId;
        {
            Hub first, second;
            QVERIFY(first.start(identity, path));
            QVERIFY(!second.start(identity, path));
            Client c;
            storedId = c.signIn(first, identity, request);
            const auto token = QByteArray::fromHex(request["token"].toString().toLatin1());
            const auto pub = QByteArray::fromHex(request["pub"].toString().toLatin1());
            QCOMPARE(storedId.toLatin1(), QCryptographicHash::hash(token + pub, QCryptographicHash::Sha256).toHex());
        }
        {
            Hub restarted;
            restarted.directory.registrationOpen = false;
            QVERIFY(restarted.start(identity, path));
            request["user"] = "test_user";
            request["name"] = "已改名";
            request["create"] = false;
            Client c;
            QCOMPARE(c.signIn(restarted, identity, request), storedId);
            const auto rows = c.next()["list"].toArray();
            QCOMPARE(rows.size(), 1);
            QCOMPARE(rows.first().toObject()["name"].toString(), QString("已改名"));
        }
        QFile file(tmp.filePath("accounts.sqlite3"));
        QVERIFY(file.open(QIODevice::ReadWrite));
        auto data = file.readAll();
        QVERIFY(data.contains(storedId.toLatin1()));
        for (const auto &key : {"password", "token", "pub"})
            QVERIFY(!data.contains(request[key].toString().toLatin1()));
        data.replace(storedId.toLatin1(), QByteArray(64, 'z'));
        QVERIFY(file.resize(0) && file.seek(0));
        QCOMPARE(file.write(data), data.size());
        file.close();
        Hub invalid;
        QVERIFY(!invalid.start(identity, path));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), data);
    }

    void coversStayWithTheAuthenticatedDevice()
    {
        const auto file = tmp.filePath("covers.json");
        auto first = login("first", true);
        auto second = login("second", true);
        first["deviceCards"] = second["deviceCards"] = true;
        // The headless service stores opaque, bounded JPEG envelopes. Only
        // the Windows client decodes and checks dimensions.
        const auto jpeg = QString::fromLatin1(QByteArray::fromHex("ffd81122ffd9").toBase64());
        QString id;
        {
            Hub hub;
            QVERIFY(hub.start(identity, file));
            Client owner, other;
            id = owner.signIn(hub, identity, first);
            QVERIFY(!id.isEmpty());
            QCOMPARE(owner.op(), "devices");
            QVERIFY(!other.signIn(hub, identity, second).isEmpty());
            QCOMPARE(other.op(), "devices");
            owner.send({{"op","setCover"}, {"jpeg", "not-base64"}});
            QCOMPARE(owner.op(), "coverError");
            owner.send({{"op","setCover"}, {"jpeg", jpeg}});
            QCOMPARE(owner.op(), "devices");
            QCOMPARE(owner.op(), "coverSaved");
            other.send({{"op","getCover"}, {"id",id}});
            const auto denied = other.next();
            QCOMPARE(denied["op"].toString(), "cover");
            QVERIFY(denied["jpeg"].toString().isEmpty());
            other.send({{"op","setCover"}, {"id",id}, {"jpeg", ""}});
            QCOMPARE(other.op(), "coverError");
            owner.send({{"op","renameDevice"}, {"id",id}, {"name","Office"}});
            QCOMPARE(owner.op(), "devices");
            QCOMPARE(owner.op(), "renamed");
        }
        Hub restarted;
        QVERIFY(restarted.start(identity, file));
        auto laptop = login("first", false);
        laptop["deviceCards"] = true;
        Client peer;
        QVERIFY(!peer.signIn(restarted, identity, laptop).isEmpty());
        const auto rows = peer.next()["list"].toArray();
        QCOMPARE(rows.size(), 2);
        QString renamed;
        for (const auto &row : rows)
            if (row.toObject()["id"].toString() == id) renamed = row.toObject()["name"].toString();
        QCOMPARE(renamed, "Office");
        peer.send({{"op","getCover"}, {"id",id}});
        QCOMPARE(peer.next()["jpeg"].toString(), jpeg);
        peer.send({{"op","remove"}, {"id",id}});
        QCOMPARE(peer.op(), "devices");
        peer.send({{"op","getCover"}, {"id",id}});
        const auto gone = peer.next();
        QCOMPARE(gone["op"].toString(), "cover");
        QVERIFY(gone["jpeg"].toString().isEmpty());
    }

    void migrateLegacyWithoutChangingCredentials()
    {
        auto request = login("legacy", true);
        QString id;
        {
            Hub old;
            QVERIFY(old.start(identity, tmp.filePath("source.json")));
            Client client;
            id = client.signIn(old, identity, request);
            QVERIFY(!id.isEmpty());
        }
        QJsonObject record;
        {
            auto sql = QSqlDatabase::addDatabase("QSQLITE", "legacy-fixture");
            sql.setDatabaseName(tmp.filePath("source.sqlite3"));
            QVERIFY(sql.open());
            QSqlQuery q(sql);
            QVERIFY(q.exec("SELECT salt,digest FROM users WHERE username='legacy'") && q.next());
            record = {{"salt", QString::fromLatin1(q.value(0).toByteArray().toHex())},
                      {"digest", QString::fromLatin1(q.value(1).toByteArray().toHex())},
                      {"devices", QJsonObject{{id, "旧设备"}}}};
        }
        QSqlDatabase::removeDatabase("legacy-fixture");
        const auto bytes = QJsonDocument(QJsonObject{{"format", 1}, {"iterations", 600000},
            {"accounts", QJsonObject{{"legacy", record}}}}).toJson();
        QFile file(tmp.filePath("legacy.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();
        request["create"] = false;
        request["installation"] = randomHex();
        QString number;
        for (int i = 0; i < 2; ++i) {
            Hub migrated;
            migrated.directory.registrationOpen = false;
            QVERIFY(migrated.start(identity, file.fileName()));
            Client c;
            QVERIFY(c.dial(migrated, identity));
            c.send(request);
            const auto reply = c.next();
            QCOMPARE(reply["op"], "welcome");
            QCOMPARE(reply["id"], id);
            if (!i) number = reply["number"].toString();
            QCOMPARE(number.size(), 9);
            QCOMPARE(reply["number"], number);
            QCOMPARE(c.next()["list"].toArray().size(), 1);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), bytes);
            file.close();
        }
        QFile broken(tmp.filePath("broken.json"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write(bytes.left(40));
        broken.close();
        Hub invalid;
        QVERIFY(!invalid.start(identity, broken.fileName()));
        QVERIFY(!QFile::exists(tmp.filePath("broken.sqlite3")));
    }

    void loginPolicyMalformedMessagesAndThrottle()
    {
        Hub h;
        QVERIFY(h.start(identity, tmp.filePath("policy.json")));
        h.directory.registrationOpen = false;
        for (const auto &msg : {login("name", true), QJsonObject{{"op", "call"}}, QJsonObject{}}) {
            Client c;
            QVERIFY(c.dial(h, identity));
            c.send(msg);
            QCOMPARE(c.op(), QString("fatal"));
        }
        Client large;
        QVERIFY(large.dial(h, identity));
        large.write(QByteArray(65537, 'x'));
        QCOMPARE(large.op(), QString("fatal"));
        h.directory.registrationOpen = true;
        auto msg = login("name", true);
        msg["pub"] = QString(64, '0');
        Client invalid;
        QVERIFY(invalid.dial(h, identity));
        invalid.send(msg);
        QCOMPARE(invalid.op(), QString("fatal"));
        Client first;
        QVERIFY(!first.signIn(h, identity, login("name", true)).isEmpty());
        auto request = login("name", false);
        request["password"] = "incorrect password";
        for (int i = 0; i < 9; ++i) {
            Client c;
            QVERIFY(c.dial(h, identity));
            c.send(request);
            const auto result = c.next();
            QCOMPARE(result["op"].toString(), QString("fatal"));
            QVERIFY(result["message"].toString().contains(i < 8 ? "密码" : "频繁"));
        }
    }

    void updateLogin_data()
    {
        QTest::addColumn<QString>("mode");
        for (auto *mode : {"once", "expired", "removed", "passwordLogin"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void updateLogin()
    {
        QFETCH(QString, mode);
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath(mode + ".json")));
        if (mode == "expired") hub.directory.updateLoginLifetimeMs = 50;
        auto original = login("updates", true);
        original["installation"] = randomHex();
        Client host, observer;
        QVERIFY(host.dial(hub, identity));
        host.send(original);
        const auto welcome = host.next();
        QVERIFY(welcome["updateLogin"].toBool());
        QCOMPARE(host.op(), "devices");
        QVERIFY(!observer.signIn(hub, identity, login("updates", false)).isEmpty());
        QCOMPARE(observer.op(), "devices");
        QCOMPARE(host.op(), "devices");
        const QJsonObject prepare{{"op", "prepareUpdate"}, {"sid", ""}, {"request", randomHex()}};
        host.send(prepare);
        QVERIFY(!host.next()["accepted"].toBool()); // no desktop in progress
        host.send({{"op", "manual"}, {"busy", true}});
        QCOMPARE(host.op(), "devices");
        QCOMPARE(observer.op(), "devices");
        host.send(prepare);
        const auto answer = host.next();
        QVERIFY(answer["accepted"].toBool());
        QCOMPARE(answer["request"], prepare["request"]);
        QCOMPARE(answer["ticket"].toString().size(), 64);
        original["create"] = false;
        auto resume = original;
        resume["op"] = "resumeUpdate";
        resume.remove("password");
        resume["ticket"] = answer["ticket"];
        const auto denied = [&](QJsonObject request) {
            Client invalid;
            QVERIFY(invalid.dial(hub, identity));
            invalid.send(request);
            QCOMPARE(invalid.op(), "fatal");
        };
        denied(resume); // a live client must not be kicked out
        host.disconnectFromHost();
        QCOMPARE(observer.op(), "devices");
        if (mode == "expired") QTest::qWait(80);
        if (mode == "removed") {
            observer.send({{"op", "remove"}, {"id", welcome["id"]}});
            QCOMPARE(observer.next()["list"].toArray().size(), 1);
        }
        if (mode == "passwordLogin") {
            Client regular;
            QCOMPARE(regular.signIn(hub, identity, original), welcome["id"].toString());
            QCOMPARE(observer.op(), "devices");
            regular.disconnectFromHost();
            QCOMPARE(observer.op(), "devices");
        }
        if (mode == "once") {
            for (auto field : {"ticket", "token", "installation", "pub", "user", "name"}) {
                auto wrong = resume;
                wrong[field] = field == QString("user") || field == QString("name") ? "other" : randomHex();
                denied(wrong);
            }
            Client restored;
            QVERIFY(restored.dial(hub, identity));
            restored.send(resume);
            const auto result = restored.next();
            QCOMPARE(result["op"], "welcome");
            QCOMPARE(result["id"], welcome["id"]);
            QCOMPARE(result["number"], welcome["number"]);
            QCOMPARE(observer.op(), "devices");
            restored.disconnectFromHost();
            QCOMPARE(observer.op(), "devices");
        }
        denied(resume); // consumed, expired, revoked, or superseded
    }

    void accountBoundPresenceAndCalls()
    {
        Hub h;
        QVERIFY(h.start(identity, tmp.filePath("presence.json")));
        Client a, b, third, duplicate;
        auto first = login("team", true);
        const auto aId = a.signIn(h, identity, first);
        QVERIFY(!aId.isEmpty());
        QCOMPARE(a.op(), QString("devices"));
        first["create"] = false;
        QVERIFY(duplicate.dial(h, identity));
        duplicate.send(first);
        QCOMPARE(duplicate.op(), QString("fatal"));

        auto second = login("team", false);
        const auto bId = b.signIn(h, identity, second);
        QVERIFY(!bId.isEmpty() && bId != aId);
        QCOMPARE(b.op(), QString("devices"));
        const auto rows = a.next()["list"].toArray();
        QCOMPARE(rows.size(), 2);
        for (const auto row : rows) QVERIFY(row.toObject()["online"].toBool());
        const auto thirdId = third.signIn(h, identity, login("other", true));
        QVERIFY(!thirdId.isEmpty());
        QCOMPARE(third.next()["list"].toArray().size(), 1);
        for (const auto &id : {thirdId, aId}) {
            a.send({{"op", "call"}, {"id", id}});
            QCOMPARE(a.op(), QString("error"));
        }
        a.send({{"op", "remove"}, {"id", bId}});
        QCOMPARE(a.op(), QString("error"));
        a.send({{"op", "call"}, {"id", bId}});
        const auto begin = a.next();
        QCOMPARE(begin["op"].toString(), QString("begin"));
        QCOMPARE(begin["observed"].toString(), QString("127.0.0.1"));
        QCOMPARE(begin["pub"], second["pub"]);
        QVERIFY(!begin["host"].toBool());
        const auto sid = begin["sid"].toString();
        const auto host = b.next();
        QVERIFY(host["host"].toBool());
        QCOMPARE(host["sid"].toString(), sid);
        third.send({{"op", "end"}, {"sid", sid}});
        third.send({{"op", "ping"}});
        QCOMPARE(third.op(), QString("pong"));
        b.send({{"op", "call"}, {"id", aId}});
        QCOMPARE(b.op(), QString("error"));
        b.send({{"op", "lan"}, {"sid", sid}, {"addresses", QJsonArray{"203.0.113.1"}}, {"port", 1}});
        QCOMPARE(a.op(), QString("end"));
        QCOMPARE(b.op(), QString("end"));

        a.send({{"op", "call"}, {"id", bId}});
        QCOMPARE(a.op(), QString("begin"));
        QCOMPARE(b.op(), QString("begin"));
        b.disconnectFromHost();
        QCOMPARE(a.op(), QString("end"));
        const auto updates = a.next()["list"].toArray();
        QCOMPARE(updates.size(), 2);
        for (const auto row : updates)
            QCOMPARE(row.toObject()["online"].toBool(), row.toObject()["id"].toString() == aId);
        a.send({{"op", "remove"}, {"id", bId}});
        const auto remaining = a.next()["list"].toArray();
        QCOMPARE(remaining.size(), 1);
        QCOMPARE(remaining.first().toObject()["id"].toString(), aId);
    }

    void legacyUpdateReservesLoginForHostOnly()
    {
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath("legacy-update.json")));
        Client host, viewer;
        auto request = login("legacy_update", true);
        request["installation"] = randomHex();
        const auto id = host.signIn(hub, identity, request);
        QVERIFY(!id.isEmpty());
        QCOMPARE(host.op(), "devices");
        QVERIFY(!viewer.signIn(hub, identity, login("legacy_update", false)).isEmpty());
        QCOMPARE(host.op(), "devices");
        QCOMPARE(viewer.op(), "devices");
        viewer.send({{"op", "call"}, {"id", id}});
        const auto sid = host.next()["sid"].toString();
        QCOMPARE(viewer.next()["sid"], sid);
        QCOMPARE(host.op(), "devices"); // presence update for the busy installation
        QCOMPARE(viewer.op(), "devices");
        host.send({{"op", "lan"}, {"sid", sid}, {"addresses", QJsonArray{}}, {"port", 0}});
        QCOMPARE(viewer.op(), "lan");
        viewer.send({{"op", "next"}, {"sid", sid}, {"stage", "lan"}});
        QCOMPARE(viewer.op(), "punch");
        QCOMPARE(host.op(), "punch");
        for (auto *client : {&viewer, &host})
            client->send({{"op", "connected"}, {"sid", sid}, {"stage", "p2p"}});
        QCOMPARE(viewer.op(), "commit");
        QCOMPARE(host.op(), "commit");
        const auto room = relay::room("one-time-update-invitation"), key = relay::nonce();
        const QJsonObject reserve{{"op", "updateRoom"}, {"sid", sid},
                                  {"room", QString::fromLatin1(room.toHex())},
                                  {"key", QString::fromLatin1(key.toHex())}};
        viewer.send(reserve);
        QCOMPARE(viewer.next()["accepted"], false);
        host.send(reserve);
        const auto result = host.next();
        QCOMPARE(result["accepted"], true);
        QVERIFY(!result.contains("ticket"));
        host.send(reserve);
        QCOMPARE(host.next()["accepted"], false);
        host.disconnectFromHost();
        QCOMPARE(viewer.op(), "end");
        request.remove("password");
        request["create"] = false;
        request["op"] = "resumeUpdate";
        request["ticket"] = QString::fromLatin1(relay::legacyUpdateLogin(room, key).toHex());
        Client replacement;
        QCOMPARE(replacement.signIn(hub, identity, request), id);
    }

    void staleSignalsCannotSkipFallbackOrCommit()
    {
        Hub h;
        QVERIFY(h.start(identity, tmp.filePath("stages.json")));
        Client host, viewer;
        const auto id = host.signIn(h, identity, login("devices", true));
        QVERIFY(!id.isEmpty());
        QCOMPARE(host.op(), QString("devices"));
        QVERIFY(!viewer.signIn(h, identity, login("devices", false)).isEmpty());
        QCOMPARE(host.op(), QString("devices"));
        QCOMPARE(viewer.op(), QString("devices"));
        viewer.send({{"op", "call"}, {"id", id}});
        const auto sid = host.next()["sid"].toString();
        QCOMPARE(viewer.next()["sid"].toString(), sid);
        host.send({{"op", "lan"}, {"sid", sid}, {"addresses", QJsonArray{"127.0.0.1"}}, {"port", 45873}});
        QCOMPARE(viewer.op(), QString("lan"));
        host.send({{"op", "connected"}, {"sid", sid}, {"stage", "lan"}});
        host.send({{"op", "next"}, {"sid", sid}, {"stage", "lan"}});
        QCOMPARE(host.op(), QString("punch"));
        QCOMPARE(viewer.op(), QString("punch"));
        // Delayed LAN failure and success notifications must be ignored.
        viewer.send({{"op", "next"}, {"sid", sid}, {"stage", "lan"}});
        viewer.send({{"op", "connected"}, {"sid", sid}, {"stage", "lan"}});
        viewer.send({{"op", "connected"}, {"sid", sid}, {"stage", "p2p"}});
        viewer.send({{"op", "ping"}});
        QCOMPARE(viewer.op(), QString("pong"));
        host.send({{"op", "connected"}, {"sid", sid}, {"stage", "p2p"}});
        QCOMPARE(host.op(), QString("commit"));
        QCOMPARE(viewer.op(), QString("commit"));
        viewer.send({{"op", "next"}, {"sid", sid}, {"stage", "p2p"}});
        viewer.send({{"op", "end"}, {"sid", sid}});
        QCOMPARE(host.op(), QString("end"));
    }
};

QTEST_GUILESS_MAIN(DirectoryTests)
#include "directory_tests.moc"
