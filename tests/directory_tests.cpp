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

QJsonObject device(const QJsonObject &message, const QString &id)
{
    if (message["op"] == "devices") {
        for (const auto &row : message["list"].toArray())
            if (row.toObject()["id"] == id) return row.toObject();
    }
    return {};
}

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

    void reinstallationReplacesOnlyMatchingOfflineDevice()
    {
        const auto path = tmp.filePath("reinstall.json");
        auto phone = login("family", true);
        phone["installation"] = randomHex();
        phone["deviceKey"] = randomHex();
        phone["platform"] = "android";
        phone["deviceType"] = "phone";
        phone["brand"] = "荣耀";
        phone["model"] = "X50 (ALI-AN00)";
        phone["system"] = "Android 14";
        phone["rememberLogin"] = phone["deviceCards"] = true;
        auto reinstall = phone;
        reinstall["token"] = randomHex();
        reinstall["pub"] = randomHex();
        reinstall["installation"] = randomHex();
        reinstall["name"] = "新安装";
        reinstall["create"] = false;
        reinstall["keepName"] = true;
        QJsonObject original;
        {
            Hub hub;
            QVERIFY(hub.start(identity, path));
            Client client;
            QVERIFY(client.dial(hub, identity));
            client.send(phone);
            original = client.next();
            QCOMPARE(original["op"], "welcome");
            const auto row = device(client.next(), original["id"].toString());
            QCOMPARE(row["deviceType"], "phone");
            QCOMPARE(row["number"], original["number"]);
            QVERIFY(!row.contains("deviceKey") && !row.contains("locator"));
            Client duplicate;
            QVERIFY(duplicate.dial(hub, identity));
            duplicate.send(reinstall);
            QCOMPARE(duplicate.op(), "fatal");
        }
        Hub restarted;
        QVERIFY(restarted.start(identity, path));
        auto twin = reinstall;
        twin["token"] = randomHex();
        twin["installation"] = randomHex();
        twin["deviceKey"] = randomHex();
        Client other;
        const auto otherId = other.signIn(restarted, identity, twin);
        QVERIFY(!otherId.isEmpty());
        const auto before = other.next();
        QCOMPARE(before["list"].toArray().size(), 2);
        const auto offline = device(before, original["id"].toString());
        QCOMPARE(offline["brand"], "荣耀");
        QCOMPARE(offline["model"], "X50 (ALI-AN00)");
        QCOMPARE(offline["system"], "Android 14");
        QCOMPARE(offline["online"], false);
        QVERIFY(!offline.contains("canHost"));
        Client replacement;
        QVERIFY(replacement.dial(restarted, identity));
        replacement.send(reinstall);
        const auto current = replacement.next();
        QCOMPARE(current["op"], "welcome");
        QVERIFY(current["id"] != original["id"]);
        QCOMPARE(current["number"], original["number"]);
        QCOMPARE(current["name"], phone["name"]);
        const auto after = replacement.next();
        QCOMPARE(after["list"].toArray().size(), 2);
        QVERIFY(device(after, original["id"].toString()).isEmpty());
        QCOMPARE(device(after, otherId)["online"], true);
        QCOMPARE(device(after, current["id"].toString())["canHost"], false);
        phone.remove("password");
        phone["op"] = "resumeLogin";
        phone["create"] = false;
        phone["loginTicket"] = original["loginTicket"];
        Client retired;
        QVERIFY(retired.dial(restarted, identity));
        retired.send(phone);
        QCOMPARE(retired.next()["code"], "loginInvalid");
        replacement.send({{"op","ping"}, {"refresh",true}});
        QCOMPARE(replacement.op(), "devices");
        QCOMPARE(replacement.op(), "pong");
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

    void feedbackIsPrivateAndSurvivesRestart()
    {
        const auto file = tmp.filePath("feedback.json");
        auto phone = login("owner", true);
        phone["platform"] = "android";
        const auto request = randomHex().left(32);
        const QString text = "切换应用后\n画面显示 '连接中' 😶";
        const QJsonObject report{{"op", "feedback"}, {"requestId", request}, {"kind", "issue"}, {"text", text},
                                 {"user", "spoofed"}, {"device", randomHex()}};
        QString id;
        {
            Hub hub;
            QVERIFY(hub.start(identity, file));
            Client guest, owner, observer;
            QVERIFY(guest.dial(hub, identity));
            guest.send(report);
            QCOMPARE(guest.op(), "fatal");
            QVERIFY(owner.dial(hub, identity));
            owner.send(phone);
            const auto welcome = owner.next();
            QCOMPARE(welcome["feedback"], true);
            id = welcome["id"].toString();
            QCOMPARE(owner.op(), "devices");
            QVERIFY(!observer.signIn(hub, identity, login("owner", false)).isEmpty());
            QCOMPARE(observer.op(), "devices");
            QCOMPARE(owner.op(), "devices");

            auto invalid = report;
            invalid["kind"] = "wrong";
            owner.send(invalid);
            QCOMPARE(owner.next()["ok"], false);
            invalid = report;
            invalid["requestId"] = "x";
            owner.send(invalid);
            QCOMPARE(owner.next()["ok"], false);
            for (const auto &bad : QStringList{" \t\n", QString(501, 'a'), QString(1, QChar(0))}) {
                invalid = report;
                invalid["text"] = bad;
                owner.send(invalid);
                QCOMPARE(owner.next()["ok"], false);
            }
            owner.send(report);
            const auto receipt = owner.next();
            QCOMPARE(receipt["op"], "feedbackResult");
            QCOMPARE(receipt["requestId"], request);
            QCOMPARE(receipt["ok"], true);
            QVERIFY(!receipt.contains("text"));
            observer.send({{"op", "ping"}});
            QCOMPARE(observer.op(), "pong"); // No receipt or broadcast for a second device.
        }
        Hub restarted;
        QVERIFY(restarted.start(identity, file));
        phone["create"] = false;
        Client owner;
        QCOMPARE(owner.signIn(restarted, identity, phone), id);
        QCOMPARE(owner.op(), "devices");
        owner.send(report);
        QCOMPARE(owner.next()["ok"], true); // Retry after a lost acknowledgement.
        auto changed = report;
        changed["text"] = "replacement";
        owner.send(changed);
        QCOMPARE(owner.next()["ok"], false);
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "feedback-test");
            db.setDatabaseName(tmp.filePath("feedback.sqlite3"));
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("SELECT user,device,request_id,kind,text,created_ms FROM feedback") && q.next());
            QCOMPARE(q.value(0).toString(), "owner");
            QCOMPARE(q.value(1).toString(), id);
            QCOMPARE(q.value(2).toString(), request);
            QCOMPARE(q.value(3).toString(), "issue");
            QCOMPARE(q.value(4).toString(), text);
            QVERIFY(q.value(5).toLongLong() > 0);
            QVERIFY(!q.next());
            QVERIFY(q.exec("CREATE TRIGGER fail_feedback BEFORE INSERT ON feedback "
                           "BEGIN SELECT RAISE(ABORT,'temporary'); END"));
            changed["requestId"] = randomHex().left(32);
            owner.send(changed);
            const auto failure = owner.next();
            QCOMPARE(failure["ok"], false);
            QVERIFY(!failure["error"].toString().isEmpty());
            QVERIFY(q.exec("DROP TRIGGER fail_feedback"));
            owner.send(changed);
            QCOMPARE(owner.next()["ok"], true);
        }
        QSqlDatabase::removeDatabase("feedback-test");
    }

    void feedbackLimitsAreAccountScoped()
    {
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath("feedback-limits.json")));
        Client owner, other;
        QVERIFY(!owner.signIn(hub, identity, login("first", true)).isEmpty());
        QCOMPARE(owner.op(), "devices");
        QJsonObject report{{"op", "feedback"}, {"kind", "suggestion"}, {"text", QString(500, 'a')}};
        for (int i = 0; i < 10; ++i) {
            report["requestId"] = randomHex().left(32);
            owner.send(report);
            QCOMPARE(owner.next()["ok"], true);
        }
        owner.send(report);
        QCOMPARE(owner.next()["ok"], true);
        QVERIFY(!other.signIn(hub, identity, login("second", true)).isEmpty());
        QCOMPARE(other.op(), "devices");
        other.send(report); // The same request ID is independent across accounts.
        QCOMPARE(other.next()["ok"], true);
        report["requestId"] = randomHex().left(32);
        owner.send(report);
        QVERIFY(owner.next()["error"].toString().contains("24"));
        owner.send(report);
        QVERIFY(owner.next()["error"].toString().contains("频繁"));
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

    void savedLoginAcrossRestart()
    {
        const auto file = tmp.filePath("remember.json");
        auto request = login("remember", true);
        request["installation"] = randomHex();
        request["rememberLogin"] = true;
        request["deviceCards"] = true;
        QJsonObject welcome;
        {
            Hub hub;
            QVERIFY(hub.start(identity, file));
            Client host;
            QVERIFY(host.dial(hub, identity));
            host.send(request);
            welcome = host.next();
            QCOMPARE(welcome["op"], "welcome");
            QCOMPARE(welcome["loginTicket"].toString().size(), 64);
            const auto broadcast = host.next();
            QCOMPARE(broadcast["op"], "devices");
            QVERIFY(!QJsonDocument(broadcast).toJson().contains(welcome["loginTicket"].toString().toLatin1()));
        }
        auto checkStore = [&](const QString &ticket, qint64 &deadline) {
            const auto raw = QByteArray::fromHex(ticket.toLatin1());
            QFile database(tmp.filePath("remember.sqlite3"));
            QVERIFY(database.open(QIODevice::ReadOnly));
            const auto bytes = database.readAll();
            QVERIFY(!bytes.contains(raw) && !bytes.contains(ticket.toLatin1()));
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "login-test");
                db.setDatabaseName(database.fileName());
                QVERIFY(db.open());
                QSqlQuery query(db);
                QVERIFY(query.exec("SELECT digest,issued_ms,expires_ms FROM saved_logins") && query.next());
                QCOMPARE(query.value(0).toByteArray(), QCryptographicHash::hash(raw, QCryptographicHash::Sha256));
                const auto until = query.value(2).toLongLong();
                QCOMPARE(until - query.value(1).toLongLong(), 7 * Directory::DayMs);
                if (deadline) QCOMPARE(until, deadline);
                deadline = until;
                QVERIFY(!query.next());
            }
            QSqlDatabase::removeDatabase("login-test");
        };
        qint64 deadline = 0;
        checkStore(welcome["loginTicket"].toString(), deadline);
        request["op"] = "resumeLogin";
        request["create"] = false;
        request.remove("password");
        request["loginTicket"] = welcome["loginTicket"];
        request["name"] = "stale name";
        {
            Hub hub;
            QVERIFY(hub.start(identity, file));
            const auto denied = [&](const QJsonObject &msg) {
                Client c;
                QVERIFY(c.dial(hub, identity));
                c.send(msg);
                QCOMPARE(c.op(), "fatal");
            };
            for (auto field : {"user", "pub", "token", "installation", "loginTicket"}) {
                auto wrong = request;
                wrong[field] = QString(field) == "user" ? "another" : randomHex();
                denied(wrong);
            }
            auto missing = request;
            missing.remove("loginTicket");
            denied(missing);
            auto other = request;
            other["op"] = "resumeUpdate";
            other["ticket"] = request["loginTicket"];
            denied(other);
            Client c;
            QVERIFY(c.dial(hub, identity));
            c.send(request);
            const auto result = c.next();
            QCOMPARE(result["op"], "welcome");
            QCOMPARE(result["name"], welcome["name"]);
            QCOMPARE(result["number"], welcome["number"]);
            QCOMPARE(result["id"], welcome["id"]);
            QVERIFY(result["loginTicket"] != welcome["loginTicket"]);
            request["loginTicket"] = result["loginTicket"];
            denied(request); // a live session cannot be displaced
        }
        checkStore(request["loginTicket"].toString(), deadline);
        {
            Hub hub;
            QVERIFY(hub.start(identity, file));
            auto old = request;
            old["loginTicket"] = welcome["loginTicket"];
            Client stale, current;
            QVERIFY(stale.signIn(hub, identity, old).isEmpty());
            // Simulate a failed write in this throwaway database. The ticket
            // must remain valid, and the client must be told it can retry.
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "login-write-test");
                db.setDatabaseName(tmp.filePath("remember.sqlite3"));
                QVERIFY(db.open());
                QSqlQuery query(db);
                QVERIFY(query.exec("CREATE TRIGGER fail_save BEFORE UPDATE ON saved_logins "
                                   "BEGIN SELECT RAISE(ABORT,'temporary'); END"));
                Client retry;
                QVERIFY(retry.dial(hub, identity));
                retry.send(request);
                QCOMPARE(retry.next()["code"], "loginRetry");
                QVERIFY(query.exec("DROP TRIGGER fail_save"));
            }
            QSqlDatabase::removeDatabase("login-write-test");
            QVERIFY(current.dial(hub, identity));
            current.send(request);
            const auto result = current.next();
            QCOMPARE(result["op"], "welcome");
            request["loginTicket"] = result["loginTicket"];
            QCOMPARE(current.op(), "devices");
            current.send({{"op", "logout"}});
            QVERIFY(current.next()["revoked"].toBool());
        }
        Hub restarted;
        QVERIFY(restarted.start(identity, file));
        Client loggedOut;
        QVERIFY(loggedOut.signIn(restarted, identity, request).isEmpty());
    }

    void savedLoginInvalidation_data()
    {
        QTest::addColumn<QString>("mode");
        for (auto mode : {"timeout", "remove", "password", "optOut", "disable"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void savedLoginInvalidation()
    {
        QFETCH(QString, mode);
        Hub hub;
        if (mode == "timeout") hub.directory.loginLifetimeMs = 60;
        QVERIFY(hub.start(identity, tmp.filePath("saved-" + mode + ".json")));
        auto first = login("saved", true);
        first["installation"] = randomHex();
        first["rememberLogin"] = true;
        Client a, b;
        QVERIFY(a.dial(hub, identity));
        a.send(first);
        const auto reply = a.next();
        QCOMPARE(reply["loginTicket"].toString().size(), 64);
        QVERIFY(!b.signIn(hub, identity, login("saved", false)).isEmpty());
        QCOMPARE(b.op(), "devices");
        a.disconnectFromHost();
        QCOMPARE(b.op(), "devices");
        first["create"] = false;
        if (mode == "timeout") QTest::qWait(80);
        if (mode == "disable") hub.directory.loginLifetimeMs = 0;
        if (mode == "remove") {
            b.send({{"op", "remove"}, {"id", reply["id"]}});
            QCOMPARE(b.next()["list"].toArray().size(), 1);
        }
        if (mode == "password" || mode == "optOut") {
            Client password;
            QVERIFY(password.dial(hub, identity));
            first["rememberLogin"] = mode == "password";
            password.send(first);
            const auto second = password.next();
            QCOMPARE(second["op"], "welcome");
            QCOMPARE(second.contains("loginTicket"), mode == "password");
            QCOMPARE(b.op(), "devices");
            password.disconnectFromHost();
            QCOMPARE(b.op(), "devices");
        }
        first["op"] = "resumeLogin";
        first.remove("password");
        first["loginTicket"] = reply["loginTicket"];
        Client stale;
        QVERIFY(stale.dial(hub, identity));
        stale.send(first);
        QCOMPARE(stale.next()["code"], "loginInvalid");
    }

    void updateLogin_data()
    {
        QTest::addColumn<QString>("mode");
        for (auto *mode : {"once", "expired", "removed", "passwordLogin", "viewerOnly"})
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
        if (mode == "once" || mode == "viewerOnly") {
            for (auto field : {"ticket", "token", "installation", "pub", "user", "name"}) {
                auto wrong = resume;
                wrong[field] = field == QString("user") || field == QString("name") ? "other" : randomHex();
                denied(wrong);
            }
            Client restored;
            if (mode == "viewerOnly") {
                resume["platform"] = "desktop";
                resume["canHost"] = false;
            }
            QVERIFY(restored.dial(hub, identity));
            restored.send(resume);
            const auto result = restored.next();
            QCOMPARE(result["op"], "welcome");
            QCOMPARE(result["id"], welcome["id"]);
            QCOMPARE(result["number"], welcome["number"]);
            QCOMPARE(device(observer.next(), welcome["id"].toString())["canHost"], mode == "once");
            QCOMPARE(restored.op(), "devices");
            restored.send({{"op", "offer"}, {"enabled", true}});
            QCOMPARE(restored.op(), mode == "once" ? "code" : "offerDenied");
            restored.disconnectFromHost();
            QCOMPARE(observer.op(), "devices");
        }
        denied(resume); // consumed, expired, revoked, or superseded
    }

    void viewerOnlyDevices()
    {
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath("viewer-only.json")));
        auto request = login("roles", true);
        request["installation"] = randomHex();
        request["platform"] = "Android";
        request["canHost"] = false;
        request["rememberLogin"] = true;
        Client phone, pc, outside;
        QVERIFY(phone.dial(hub, identity));
        phone.send(request);
        const auto welcome = phone.next();
        QCOMPARE(welcome["op"], "welcome");
        QCOMPARE(welcome["updateLogin"], false);
        const auto id = welcome["id"].toString();
        QCOMPARE(device(phone.next(), id)["canHost"], false);

        auto desktop = login("roles", false);
        desktop["installation"] = randomHex();
        const auto pcId = pc.signIn(hub, identity, desktop);
        QVERIFY(!pcId.isEmpty());
        const auto list = pc.next();
        QCOMPARE(device(list, id)["canHost"], false);
        QCOMPARE(device(list, id)["platform"], "android");
        QCOMPARE(device(list, pcId)["platform"], "windows");
        QCOMPARE(device(list, pcId)["canHost"], true);
        QCOMPARE(phone.op(), "devices");

        pc.send({{"op", "call"}, {"id", id}, {"canHost", true}, {"platform", "windows"}});
        QCOMPARE(pc.op(), "error");
        phone.send({{"op", "offer"}, {"enabled", true}, {"canHost", true}});
        QCOMPARE(phone.op(), "offerDenied");
        auto other = login("outside", true);
        other["installation"] = randomHex();
        QVERIFY(outside.dial(hub, identity));
        outside.send(other);
        const auto guest = outside.next();
        QCOMPARE(guest["op"], "welcome");
        QCOMPARE(outside.op(), "devices");
        outside.send({{"op", "assist"}, {"number", welcome["number"]}, {"code", "000000"}});
        QCOMPARE(outside.op(), "error");
        phone.send({{"op", "manual"}, {"busy", true}});
        QCOMPARE(phone.op(), "devices");
        QCOMPARE(device(pc.next(), id)["canHost"], false);
        phone.send({{"op", "prepareUpdate"}, {"sid", ""}, {"request", randomHex()}});
        QCOMPARE(phone.next()["accepted"], false);
        phone.send({{"op", "manual"}, {"busy", false}});
        QCOMPARE(phone.op(), "devices"); // no code can be issued on returning to idle
        QCOMPARE(device(pc.next(), id)["busy"], false);
        phone.send({{"op", "call"}, {"id", pcId}});
        const auto begin = phone.next();
        QCOMPARE(begin["op"], "begin");
        QCOMPARE(begin["host"], false);
        QCOMPARE(pc.next()["host"], true);
        QCOMPARE(device(phone.next(), id)["busy"], true);
        QCOMPARE(pc.op(), "devices");
        phone.send({{"op", "end"}, {"sid", begin["sid"]}});
        QCOMPARE(pc.op(), "end");
        QCOMPARE(pc.op(), "devices");
        QCOMPARE(phone.op(), "devices");

        phone.disconnectFromHost();
        const auto offline = device(pc.next(), id);
        QCOMPARE(offline["online"], false);
        QVERIFY(!offline.contains("platform") && !offline.contains("canHost"));
        request["create"] = false;
        request["op"] = "resumeLogin";
        request["loginTicket"] = welcome["loginTicket"];
        request.remove("password");
        Client resumed;
        QCOMPARE(resumed.signIn(hub, identity, request), id);
        QCOMPARE(device(pc.next(), id)["canHost"], false);
        QCOMPARE(resumed.op(), "devices");
        pc.send({{"op", "call"}, {"id", id}});
        QCOMPARE(pc.op(), "error");
        resumed.send({{"op", "offer"}, {"enabled", true}});
        QCOMPARE(resumed.op(), "offerDenied");
        // A viewer-only login must still be able to initiate cross-account assistance.
        outside.send({{"op", "offer"}, {"enabled", true}});
        const auto offer = outside.next();
        QCOMPARE(offer["op"], "code");
        resumed.send({{"op", "assist"}, {"number", guest["number"]}, {"code", offer["code"]}});
        const auto started = resumed.next();
        QCOMPARE(started["op"], "begin");
        QCOMPARE(started["assist"], true);
        QCOMPARE(started["host"], false);
        const auto invited = outside.next();
        QCOMPARE(invited["host"], true);
        QCOMPARE(invited["offer"], offer["offer"]);
        QCOMPARE(invited["sid"], started["sid"]);
        resumed.send({{"op", "end"}, {"sid", started["sid"]}});
        QCOMPARE(outside.op(), "devices");
        QCOMPARE(outside.op(), "end");
        QCOMPARE(outside.op(), "code");
        QCOMPARE(device(resumed.next(), id)["busy"], true);
        QCOMPARE(device(resumed.next(), id)["busy"], false);
    }

    void capabilityFields()
    {
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath("capabilities.json")));
        const auto enroll = login("caps", true);
        for (const auto &bad : QList<QJsonObject>{
                 {{"platform", ""}}, {{"platform", 17}}, {{"platform", "Android\n"}},
                 {{"platform", QString(33, 'a')}}, {{"canHost", "false"}},
                 {{"canHost", 0}}, {{"canHost", QJsonValue::Null}}}) {
            auto request = enroll;
            for (auto it = bad.begin(); it != bad.end(); ++it) request[it.key()] = it.value();
            Client client;
            QVERIFY(client.dial(hub, identity));
            client.send(request);
            QCOMPARE(client.op(), "fatal");
        }
        Client old;
        QVERIFY(!old.signIn(hub, identity, enroll).isEmpty());
        QCOMPARE(old.op(), "devices");
        auto request = login("caps", false);
        request["canHost"] = false;
        Client limited;
        const auto limitedId = limited.signIn(hub, identity, request);
        QVERIFY(!limitedId.isEmpty());
        QCOMPARE(device(old.next(), limitedId)["canHost"], false);
        old.send({{"op", "call"}, {"id", limitedId}});
        QCOMPARE(old.op(), "error");
        // Reconnect the same id as an old client. Nothing was stored in SQLite.
        limited.disconnectFromHost();
        QCOMPARE(old.op(), "devices");
        request.remove("canHost");
        Client legacy;
        QCOMPARE(legacy.signIn(hub, identity, request), limitedId);
        QCOMPARE(device(old.next(), limitedId)["canHost"], true);
        for (bool explicitHost : {false, true}) {
            Client mobile;
            auto android = login("caps", false);
            android["platform"] = "android";
            if (explicitHost) android["canHost"] = true;
            const auto id = mobile.signIn(hub, identity, android);
            QVERIFY(!id.isEmpty());
            QCOMPARE(device(old.next(), id)["canHost"], false);
            mobile.disconnectFromHost();
            QCOMPARE(old.op(), "devices");
        }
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

    void multiHostAuthorizationCapacityAndTeardown()
    {
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath("multi.json")));
        Client host, viewers[5];
        auto request = login("multi", true);
        request["installation"] = randomHex();
        request["multiHost"] = true;
        QVERIFY(host.dial(hub, identity));
        host.send(request);
        const auto welcome = host.next();
        QCOMPARE(welcome["multiHost"], true);
        const auto id = welcome["id"].toString();
        const QJsonObject dial{{"op", "call"}, {"id", id}};
        QList<Client *> online{&host};
        const auto presence = [&](int count, bool busy) {
            for (auto *c : std::as_const(online)) {
                const auto row = device(c->next(), id);
                QCOMPARE(row["controllers"].toInt(-1), count);
                QCOMPARE(row["busy"], busy);
            }
        };
        presence(0, false);
        QString lastId;
        for (auto &viewer : viewers) {
            lastId = viewer.signIn(hub, identity, login("multi", false));
            QVERIFY(!lastId.isEmpty());
            online << &viewer;
            presence(0, false);
        }
        QStringList sessions;
        for (int i = 0; i < 4; ++i) {
            auto &viewer = viewers[i];
            viewer.send(dial);
            const auto sid = host.next()["sid"].toString();
            QVERIFY(!sid.isEmpty() && !sessions.contains(sid));
            sessions << sid;
            QCOMPARE(viewer.next()["sid"], sid);
            presence(i, true);
            host.send({{"op", "lan"}, {"sid", sid}, {"addresses", QJsonArray{}}, {"port", 0}});
            QCOMPARE(viewer.op(), "lan");
            for (auto *client : {&viewer, &host})
                client->send({{"op", "connected"}, {"sid", sid}, {"stage", "lan"}});
            QCOMPARE(viewer.op(), "commit");
            QCOMPARE(host.op(), "commit");
            // Neither TLS completion nor a viewer assertion is host consent.
            viewer.send({{"op", "controlGranted"}, {"sid", sid}});
            viewer.send({{"op", "ping"}});
            QCOMPARE(viewer.op(), "pong");
            viewers[4].send(dial);
            QCOMPARE(viewers[4].op(), "error");
            host.send({{"op", "controlGranted"}, {"sid", sid}});
            presence(i + 1, i == 3);
        }
        viewers[4].send(dial);
        QCOMPARE(viewers[4].op(), "error");
        const QJsonObject update{{"op", "prepareUpdate"}, {"request", randomHex()}, {"sid", sessions.first()}};
        host.send(update);
        QCOMPARE(host.next()["accepted"], false);
        // A viewer may not terminate a sibling. A host can remove one session,
        // and duplicate ends of an old session cannot affect a remaining one.
        viewers[0].send({{"op", "end"}, {"sid", sessions[2]}});
        viewers[0].send({{"op", "ping"}});
        QCOMPARE(viewers[0].op(), "pong");
        host.send({{"op", "end"}, {"sid", sessions[2]}});
        QCOMPARE(viewers[2].next()["sid"], sessions[2]);
        presence(3, false);
        host.send({{"op", "end"}, {"sid", sessions[2]}});
        for (auto *client : {&host, &viewers[0]}) {
            client->send({{"op", "call"}, {"id", lastId}});
            QCOMPARE(client->op(), "error");
        }
        host.send({{"op", "manual"}, {"busy", true}});
        presence(3, true);
        viewers[4].send(dial);
        QCOMPARE(viewers[4].op(), "error");
        host.send({{"op", "manual"}, {"busy", false}});
        presence(3, false);
        host.disconnectFromHost();
        for (const int i : {0, 1, 3}) {
            const auto end = viewers[i].next();
            QCOMPARE(end["op"], "end");
            QCOMPARE(end["sid"], sessions[i]);
        }
        for (auto &viewer : viewers)
            QCOMPARE(device(viewer.next(), id)["online"], false);
    }

    void multiHostAssistAndUpdateStayExclusive()
    {
        Hub hub;
        QVERIFY(hub.start(identity, tmp.filePath("multi-special.json")));
        Client host, viewer, observer;
        auto request = login("exclusive", true);
        request["installation"] = randomHex();
        request["multiHost"] = true;
        QVERIFY(host.dial(hub, identity));
        host.send(request);
        const auto welcome = host.next();
        const auto id = welcome["id"].toString();
        QCOMPARE(host.op(), "devices");
        auto client = login("exclusive", false);
        client["installation"] = randomHex();
        QVERIFY(!viewer.signIn(hub, identity, client).isEmpty());
        QCOMPARE(host.op(), "devices");
        QCOMPARE(viewer.op(), "devices");
        QVERIFY(!observer.signIn(hub, identity, login("exclusive", false)).isEmpty());
        const auto checkBusy = [&](bool busy) {
            for (auto *c : {&host, &viewer, &observer})
                QCOMPARE(device(c->next(), id)["busy"], busy);
        };
        checkBusy(false);
        const QJsonObject dial{{"op", "call"}, {"id", id}};
        for (const bool assist : {true, false}) {
            if (assist) {
                host.send({{"op", "offer"}, {"enabled", true}});
                const auto code = host.next()["code"].toString();
                QCOMPARE(code.size(), 6);
                viewer.send({{"op", "assist"}, {"number", welcome["number"]}, {"code", code}});
            } else viewer.send(dial);
            const auto sid = host.next()["sid"].toString();
            QVERIFY(!sid.isEmpty());
            QCOMPARE(viewer.next()["sid"], sid);
            checkBusy(true);
            viewer.send({{"op", "next"}, {"sid", sid}, {"stage", "lan"}});
            QCOMPARE(viewer.op(), "punch");
            QCOMPARE(host.op(), "punch");
            for (auto *c : {&host, &viewer})
                c->send({{"op", "connected"}, {"sid", sid}, {"stage", "p2p"}});
            QCOMPARE(viewer.op(), "commit");
            QCOMPARE(host.op(), "commit");
            host.send({{"op", "controlGranted"}, {"sid", sid}});
            checkBusy(assist);
            if (assist) {
                host.send({{"op", "offer"}, {"enabled", false}});
            } else {
                host.send({{"op", "prepareUpdate"}, {"request", randomHex()}, {"sid", sid}});
                QCOMPARE(host.next()["accepted"], true);
                checkBusy(true);
            }
            observer.send(dial);
            QCOMPARE(observer.op(), "error");
            viewer.send({{"op", "end"}, {"sid", sid}});
            QCOMPARE(host.op(), "end");
            checkBusy(false);
        }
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
