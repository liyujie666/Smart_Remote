#include "hubstore.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryFile>
#include <QUuid>
#include <openssl/crypto.h>

namespace {
constexpr int DbLimit = 16 * 1024 * 1024;
constexpr int InstallationLimit = HubStore::UserLimit * HubStore::DeviceLimit * 4;

QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex()); }

QByteArray binary(const QString &s)
{
    if (s.size() != 64) return {};
    const auto bytes = QByteArray::fromHex(s.toLatin1());
    return bytes.size() == 32 && hex(bytes) == s ? bytes : QByteArray();
}

}

bool HubStore::validUser(const QString &user)
{
    static const QRegularExpression re(R"(\A[a-z0-9_.-]{3,32}\z)");
    return re.match(user).hasMatch();
}

bool HubStore::validName(const QString &name)
{
    static const QRegularExpression unsafe(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}<>&])");
    return !name.isEmpty() && name.size() <= 48 && name == name.trimmed()
        && name.isValidUtf16() && !unsafe.match(name).hasMatch();
}

bool HubStore::import(const QString &file)
{
    QFile input(file);
    if (!input.exists()) return true;
    if (!input.open(QIODevice::ReadOnly) || input.size() > DbLimit) return false;
    const auto bytes = input.read(DbLimit + 1);
    if (input.error() != QFileDevice::NoError || bytes.size() != input.size()) return false;
    const auto doc = QJsonDocument::fromJson(bytes).object();
    if (doc["format"].toInt() != 1 || doc["iterations"].toInt() != Iterations
        || !doc["accounts"].isObject()) return false;
    const auto users = doc["accounts"].toObject();
    if (users.size() > UserLimit) return false;
    for (auto i = users.begin(); i != users.end(); ++i) {
        const auto row = i.value().toObject();
        AccountRecord a;
        a.salt = binary(row["salt"].toString());
        a.digest = binary(row["digest"].toString());
        if (!validUser(i.key()) || a.salt.isEmpty() || a.digest.isEmpty()
            || !row["devices"].isObject()) return false;
        const auto entries = row["devices"].toObject();
        if (entries.isEmpty() || entries.size() > DeviceLimit) return false;
        for (auto j = entries.begin(); j != entries.end(); ++j) {
            const auto name = j.value().toString();
            if (binary(j.key()).isEmpty() || !validName(name)) return false;
            a.devices.insert(j.key(), name);
        }
        this->users.insert(i.key(), a);
    }
    return true;
}

HubStore::~HubStore()
{
    if (!db.isValid()) return;
    const auto name = db.connectionName();
    db = {};
    QSqlDatabase::removeDatabase(name);
}

bool HubStore::open(const QString &legacyFile, OpenMode mode)
{
    // The previous server locks the JSON path. Keep that lock across migration
    // and the entire lifetime of the hub so two versions cannot run together.
    lock = std::make_unique<QLockFile>(legacyFile + ".lock");
    if (!lock->tryLock() || db.isValid()) return false;
    const auto path = legacyFile.chopped(legacyFile.endsWith(".json") ? 5 : 0) + ".sqlite3";
    db = QSqlDatabase::addDatabase("QSQLITE", QUuid::createUuid().toString());
    if (mode != OpenMode::CreateOrImport) {
        if (!QFile::exists(path)) return false;
        if (mode == OpenMode::Verify) db.setConnectOptions("QSQLITE_OPEN_READONLY");
    } else if (!QFile::exists(path)) {
        if (!import(legacyFile)) return false;
        QTemporaryFile staged(path + ".XXXXXX");
        if (!staged.open()) return false;
        staged.close();
        db.setDatabaseName(staged.fileName());
        if (!db.open() || !initialize()) return false;
        db.close();
        if (!staged.rename(path)) return false;
        staged.setAutoRemove(false);
    }
    users.clear();
    db.setDatabaseName(path);
    if (!db.open() || !load() || (mode != OpenMode::CreateOrImport && users.isEmpty())) return false;
    // Optional extension of the existing account database. Verification must
    // also work on a pre-0.9 database without changing a single byte.
    if (mode == OpenMode::Verify) return true;
    QSqlQuery q(db);
    // Feedback belongs to the operator's inbox. Removing or re-enrolling
    // a device must not silently erase a submission the Hub acknowledged.
    return q.exec("CREATE TABLE IF NOT EXISTS feedback (id INTEGER PRIMARY KEY,"
                  " user TEXT NOT NULL REFERENCES users(username), device TEXT NOT NULL,"
                  " request_id TEXT NOT NULL CHECK(length(request_id)=32),"
                  " kind TEXT NOT NULL CHECK(kind IN ('issue','suggestion','other')),"
                  " text TEXT NOT NULL CHECK(length(text) BETWEEN 1 AND 500),"
                  " created_ms INTEGER NOT NULL, UNIQUE(user,request_id))")
        && q.exec("CREATE TABLE IF NOT EXISTS device_covers (username TEXT NOT NULL, identity TEXT NOT NULL,"
                  " tag TEXT NOT NULL, jpeg BLOB NOT NULL CHECK(length(jpeg) BETWEEN 4 AND 40960),"
                  " PRIMARY KEY(username,identity), FOREIGN KEY(username,identity)"
                  " REFERENCES user_devices(username,identity) ON DELETE CASCADE)")
        && q.exec("CREATE TABLE IF NOT EXISTS device_details (username TEXT NOT NULL, identity TEXT NOT NULL,"
                  " locator TEXT, details TEXT NOT NULL, UNIQUE(username,locator),"
                  " PRIMARY KEY(username,identity), FOREIGN KEY(username,identity)"
                  " REFERENCES user_devices(username,identity) ON DELETE CASCADE)")
        && q.exec("CREATE TABLE IF NOT EXISTS saved_logins (username TEXT NOT NULL, identity TEXT NOT NULL,"
                  " digest BLOB NOT NULL CHECK(length(digest)=32), issued_ms INTEGER NOT NULL, expires_ms INTEGER NOT NULL,"
                  " PRIMARY KEY(username,identity), FOREIGN KEY(username,identity)"
                  " REFERENCES user_devices(username,identity) ON DELETE CASCADE)");
}

bool HubStore::initialize()
{
    if (!db.transaction()) return false;
    QSqlQuery q(db);
    for (const auto *statement : {
        "CREATE TABLE users (username TEXT PRIMARY KEY, salt BLOB NOT NULL, digest BLOB NOT NULL, iterations INTEGER NOT NULL)",
        "CREATE TABLE devices (installation TEXT PRIMARY KEY, number TEXT UNIQUE NOT NULL)",
        "CREATE TABLE user_devices (username TEXT REFERENCES users, identity TEXT NOT NULL, name TEXT NOT NULL,"
        " installation TEXT REFERENCES devices, PRIMARY KEY(username,identity))",
        "CREATE TABLE connection_logs (seq INTEGER PRIMARY KEY, created TEXT DEFAULT CURRENT_TIMESTAMP, event TEXT, actor TEXT, target TEXT)",
        "CREATE TABLE security_events (seq INTEGER PRIMARY KEY, created TEXT DEFAULT CURRENT_TIMESTAMP, event TEXT, actor TEXT, target TEXT)",
        "PRAGMA user_version=1"
    }) if (!q.exec(QString::fromLatin1(statement))) return false;
    for (auto u = users.cbegin(); u != users.cend(); ++u) {
        if (!insertUser(u.key(), u.value())) return false;
        for (auto d = u->devices.cbegin(); d != u->devices.cend(); ++d) {
            if (!q.prepare("INSERT INTO user_devices(username,identity,name) VALUES(?,?,?)")) return false;
            q.addBindValue(u.key());
            q.addBindValue(d.key());
            q.addBindValue(d.value());
            if (!q.exec()) return false;
        }
    }
    return db.commit();
}

bool HubStore::load()
{
    QSqlQuery q(db);
    if (!q.exec("PRAGMA foreign_keys=ON") || !q.exec("PRAGMA user_version") || !q.next()
        || q.value(0).toInt() != 1 || !q.exec("PRAGMA quick_check") || !q.next()
        || q.value(0).toString() != "ok" || !q.exec("PRAGMA foreign_key_check") || q.next()
        || !q.exec("SELECT username,salt,digest,iterations FROM users")) return false;
    while (q.next()) {
        const auto user = q.value(0).toString();
        AccountRecord a{q.value(1).toByteArray(), q.value(2).toByteArray(), {}};
        if (!validUser(user) || a.salt.size() != 32 || a.digest.size() != 32 ||
            q.value(3).toInt() != Iterations || users.size() >= UserLimit) return false;
        users.insert(user, a);
    }
    if (!q.exec("SELECT username,identity,name FROM user_devices")) return false;
    while (q.next()) {
        auto u = users.find(q.value(0).toString());
        const auto id = q.value(1).toString(), name = q.value(2).toString();
        if (u == users.end() || binary(id).isEmpty() || !validName(name)
            || u->devices.size() >= DeviceLimit) return false;
        u->devices.insert(id, name);
    }
    for (auto it = users.cbegin(); it != users.cend(); ++it)
        if (it->devices.isEmpty()) return false;
    if (!q.exec("SELECT installation,number FROM devices")) return false;
    static const QRegularExpression digits(R"(\A[1-9][0-9]{8}\z)");
    while (q.next())
        if (binary(q.value(0).toString()).isEmpty() || !digits.match(q.value(1).toString()).hasMatch())
            return false;
    return true;
}

bool HubStore::insertUser(const QString &user, const AccountRecord &record)
{
    QSqlQuery q(db);
    if (!q.prepare("INSERT INTO users VALUES(?,?,?,?)")) return false;
    q.addBindValue(user);
    q.addBindValue(record.salt);
    q.addBindValue(record.digest);
    q.addBindValue(Iterations);
    return q.exec();
}

QString HubStore::allocate(const QString &installation)
{
    QSqlQuery q(db);
    if (!q.prepare("SELECT number FROM devices WHERE installation=?")) return {};
    q.addBindValue(installation);
    if (!q.exec()) return {};
    if (q.next()) return q.value(0).toString();
    if (!q.exec("SELECT COUNT(*) FROM devices") || !q.next() || q.value(0).toInt() >= InstallationLimit)
        return {};
    for (int i = 0; i < 32; ++i) {
        const auto number = QString::number(QRandomGenerator::system()->bounded(100000000, 1000000000));
        if (!q.prepare("INSERT OR IGNORE INTO devices(installation,number) VALUES(?,?)")) return {};
        q.addBindValue(installation);
        q.addBindValue(number);
        if (!q.exec()) return {};
        if (q.numRowsAffected() == 1) return number;
    }
    return {};
}

QString HubStore::previousIdentity(const QString &user, const QString &locator) const
{
    if (locator.isEmpty()) return {};
    QSqlQuery q(db);
    if (!q.prepare("SELECT identity FROM device_details WHERE username=? AND locator=?")) return {};
    q.addBindValue(user);
    q.addBindValue(locator);
    return q.exec() && q.next() ? q.value(0).toString() : QString{};
}

QMap<QString, QJsonObject> HubStore::deviceDetails(const QString &user) const
{
    QMap<QString, QJsonObject> result;
    QSqlQuery q(db);
    if (!q.prepare("SELECT u.identity,i.details,d.number FROM user_devices u "
                   "LEFT JOIN device_details i USING(username,identity) "
                   "LEFT JOIN devices d USING(installation) WHERE u.username=?")) return {};
    q.addBindValue(user);
    if (!q.exec()) return {};
    while (q.next()) {
        auto fields = QJsonDocument::fromJson(q.value(1).toByteArray()).object();
        if (!q.value(2).isNull()) fields["number"] = q.value(2).toString();
        result.insert(q.value(0).toString(), fields);
    }
    return result;
}

bool HubStore::saveDetails(const QString &user, const QString &id, const DeviceInfo &info)
{
    if (info.details.isEmpty()) return true;
    QSqlQuery q(db);
    if (!q.prepare("INSERT INTO device_details(username,identity,locator,details) VALUES(?,?,NULLIF(?,''),?) "
                   "ON CONFLICT(username,identity) DO UPDATE SET "
                   "locator=COALESCE(excluded.locator,locator),details=excluded.details")) return false;
    q.addBindValue(user);
    q.addBindValue(id);
    q.addBindValue(info.locator);
    q.addBindValue(QString::fromUtf8(QJsonDocument(info.details).toJson(QJsonDocument::Compact)));
    return q.exec();
}

bool HubStore::enroll(const QString &user, const AccountRecord &record, const QString &id,
                      const QString &installation, QString &number,
                      const QByteArray &loginDigest, qint64 lifetimeMs,
                      const DeviceInfo &info, const QString &replaces)
{
    if (!db.transaction()) return false;
    auto rollback = qScopeGuard([this] { db.rollback(); });
    if (!users.contains(user) && !insertUser(user, record)) return false;
    if (!replaces.isEmpty()) {
        if (installation.isEmpty() || replaces == id || previousIdentity(user, info.locator) != replaces)
            return false;
        QSqlQuery retire(db);
        if (!retire.prepare("SELECT installation FROM user_devices WHERE username=? AND identity=?")) return false;
        retire.addBindValue(user);
        retire.addBindValue(replaces);
        if (!retire.exec() || !retire.next()) return false;
        const auto old = retire.value(0).toString();
        retire.finish();
        // Delete only the retired enrollment. Its saved ticket, metadata and
        // thumbnail expire atomically, never transfer trust to the new keys.
        if (!retire.prepare("DELETE FROM user_devices WHERE username=? AND identity=?")) return false;
        retire.addBindValue(user);
        retire.addBindValue(replaces);
        if (!retire.exec() || retire.numRowsAffected() != 1) return false;
        // Preserve the public assistance number only for an exclusive binding.
        // A shared installation (another account) keeps its original number.
        if (!retire.prepare("UPDATE devices SET installation=? WHERE installation=? "
                            "AND NOT EXISTS(SELECT 1 FROM user_devices WHERE installation=?) "
                            "AND NOT EXISTS(SELECT 1 FROM devices WHERE installation=?)")) return false;
        retire.addBindValue(installation);
        retire.addBindValue(old);
        retire.addBindValue(old);
        retire.addBindValue(installation);
        if (!retire.exec()) return false;
    }
    if (!installation.isEmpty()) {
        number = allocate(installation);
        if (number.isEmpty()) return false;
    }
    // Old clients omit installation. They may rename an existing device but
    // cannot erase or reassign its installation binding.
    QSqlQuery q(db);
    if (!q.prepare("INSERT INTO user_devices(username,identity,name,installation) VALUES(?,?,?,NULLIF(?,'')) "
                   "ON CONFLICT(username,identity) DO UPDATE SET name=excluded.name, "
                   "installation=COALESCE(installation,excluded.installation) "
                   "WHERE installation IS NULL OR excluded.installation IS NULL OR installation=excluded.installation"))
        return false;
    q.addBindValue(user);
    q.addBindValue(id);
    q.addBindValue(record.devices.value(id));
    q.addBindValue(installation);
    if (!q.exec() || q.numRowsAffected() != 1) return false;
    if (!saveDetails(user, id, info)) return false;
    // A password login replaces any earlier grant, including when the user
    // opts out or logs in with a client that predates saved logins.
    if (loginDigest.isEmpty()) {
        if (!revokeLogin(user, id)) return false;
    } else {
        if (installation.isEmpty() || lifetimeMs <= 0 ||
            !q.prepare("INSERT OR REPLACE INTO saved_logins(username,identity,digest,issued_ms,expires_ms)"
                       " VALUES(?,?,?,?,?)")) return false;
        const auto now = QDateTime::currentMSecsSinceEpoch();
        q.addBindValue(user);
        q.addBindValue(id);
        q.addBindValue(loginDigest);
        q.addBindValue(now);
        q.addBindValue(now + lifetimeMs);
        if (!q.exec()) return false;
    }
    if (!db.commit()) return false;
    rollback.dismiss();
    users.insert(user, record);
    return true;
}

HubStore::LoginResult HubStore::rotateLogin(const QString &user, const QString &id, const QString &installation,
                                           const QByteArray &digest, const QByteArray &replacement,
                                           qint64 lifetimeMs, QString &number)
{
    if (lifetimeMs <= 0 || installation.isEmpty() || digest.size() != 32 || replacement.size() != 32)
        return LoginResult::Invalid;
    QSqlQuery q(db);
    if (!q.prepare("SELECT s.digest,d.number FROM saved_logins s"
                   " JOIN user_devices u USING(username,identity) JOIN devices d USING(installation)"
                   " WHERE s.username=? AND s.identity=? AND u.installation=?")) return LoginResult::Unavailable;
    q.addBindValue(user);
    q.addBindValue(id);
    q.addBindValue(installation);
    if (!q.exec()) return LoginResult::Unavailable;
    if (!q.next()) return q.lastError().isValid() ? LoginResult::Unavailable : LoginResult::Invalid;
    const auto stored = q.value(0).toByteArray();
    if (stored.size() != digest.size() || CRYPTO_memcmp(stored.constData(), digest.constData(), digest.size()) != 0)
        return LoginResult::Invalid;
    const auto boundNumber = q.value(1).toString();
    q.finish();
    // Consume exactly this credential. Neither the issuance time nor the
    // absolute deadline moves on resume, even after a hub restart.
    if (!q.prepare("UPDATE saved_logins SET digest=? WHERE username=? AND identity=? AND digest=?"
                   " AND issued_ms<=? AND issued_ms>? AND expires_ms>?")) return LoginResult::Unavailable;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(replacement);
    q.addBindValue(user);
    q.addBindValue(id);
    q.addBindValue(digest);
    q.addBindValue(now);
    q.addBindValue(now - lifetimeMs);
    q.addBindValue(now);
    if (!q.exec()) return LoginResult::Unavailable;
    if (q.numRowsAffected() != 1) return LoginResult::Invalid;
    number = boundNumber;
    return LoginResult::Accepted;
}

bool HubStore::revokeLogin(const QString &user, const QString &id)
{
    QSqlQuery q(db);
    if (!q.prepare("DELETE FROM saved_logins WHERE username=? AND identity=?")) return false;
    q.addBindValue(user);
    q.addBindValue(id);
    return q.exec();
}

bool HubStore::purgeLogins(qint64 lifetimeMs)
{
    QSqlQuery q(db);
    if (!q.prepare("DELETE FROM saved_logins WHERE expires_ms<=? OR issued_ms<=? OR issued_ms>?")) return false;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(now);
    q.addBindValue(now - lifetimeMs);
    q.addBindValue(now);
    return q.exec();
}

bool HubStore::remove(const QString &user, const QString &id)
{
    QSqlQuery q(db);
    if (!q.prepare("DELETE FROM user_devices WHERE username=? AND identity=?")) return false;
    q.addBindValue(user);
    q.addBindValue(id);
    if (!q.exec() || q.numRowsAffected() != 1) return false;
    users[user].devices.remove(id);
    return true;
}

bool HubStore::renameDevice(const QString &user, const QString &id, const QString &name)
{
    if (!validName(name) || !users.value(user).devices.contains(id)) return false;
    QSqlQuery q(db);
    if (!q.prepare("UPDATE user_devices SET name=? WHERE username=? AND identity=?")) return false;
    q.addBindValue(name);
    q.addBindValue(user);
    q.addBindValue(id);
    if (!q.exec() || q.numRowsAffected() != 1) return false;
    users[user].devices[id] = name;
    return true;
}

HubStore::FeedbackResult HubStore::saveFeedback(const QString &user, const QString &device,
                                                const QString &requestId, const QString &kind,
                                                const QString &text)
{
    using Result = FeedbackResult;
    if (!users.value(user).devices.contains(device) || !db.transaction()) return Result::Unavailable;
    auto rollback = qScopeGuard([this] { db.rollback(); });
    QSqlQuery q(db);
    // The reply can be lost after commit. A retry must be acknowledged even
    // at the storage limit, but cannot replace or expose the existing entry.
    if (!q.prepare("SELECT device,kind,text FROM feedback WHERE user=? AND request_id=?"))
        return Result::Unavailable;
    q.addBindValue(user);
    q.addBindValue(requestId);
    if (!q.exec()) return Result::Unavailable;
    if (q.next()) {
        return q.value(0).toString() == device && q.value(1).toString() == kind && q.value(2).toString() == text
            ? Result::Saved : Result::Conflict;
    }
    if (q.lastError().isValid()) return Result::Unavailable;

    // Bound persistent storage per account without evicting unread feedback.
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (!q.prepare("SELECT COUNT(*),COUNT(CASE WHEN created_ms>? THEN 1 END) FROM feedback WHERE user=?"))
        return Result::Unavailable;
    q.addBindValue(now - 86400000);
    q.addBindValue(user);
    if (!q.exec() || !q.next()) return Result::Unavailable;
    if (q.value(0).toInt() >= 500) return Result::Full;
    if (q.value(1).toInt() >= 10) return Result::DailyLimit;
    q.finish();
    if (!q.prepare("INSERT INTO feedback(user,device,request_id,kind,text,created_ms) VALUES(?,?,?,?,?,?)"))
        return Result::Unavailable;
    q.addBindValue(user);
    q.addBindValue(device);
    q.addBindValue(requestId);
    q.addBindValue(kind);
    q.addBindValue(text);
    q.addBindValue(now);
    if (!q.exec() || q.numRowsAffected() != 1 || !db.commit()) return Result::Unavailable;
    rollback.dismiss();
    return Result::Saved;
}

QMap<QString, QString> HubStore::coverTags(const QString &user) const
{
    QSqlQuery q(db);
    QMap<QString, QString> tags;
    if (!q.prepare("SELECT identity,tag FROM device_covers WHERE username=?")) return {};
    q.addBindValue(user);
    if (!q.exec()) return {};
    while (q.next()) tags.insert(q.value(0).toString(), q.value(1).toString());
    return tags;
}

QByteArray HubStore::cover(const QString &user, const QString &id) const
{
    QSqlQuery q(db);
    if (!q.prepare("SELECT jpeg FROM device_covers WHERE username=? AND identity=?")) return {};
    q.addBindValue(user);
    q.addBindValue(id);
    return q.exec() && q.next() ? q.value(0).toByteArray() : QByteArray{};
}

bool HubStore::setCover(const QString &user, const QString &id, const QByteArray &jpeg)
{
    if (!users.value(user).devices.contains(id) || jpeg.size() > 40960) return false;
    QSqlQuery q(db);
    if (!q.prepare(jpeg.isEmpty() ? "DELETE FROM device_covers WHERE username=? AND identity=?" :
        "INSERT OR REPLACE INTO device_covers(username,identity,tag,jpeg) VALUES(?,?,?,?)")) return false;
    q.addBindValue(user);
    q.addBindValue(id);
    if (!jpeg.isEmpty()) {
        q.addBindValue(hex(QCryptographicHash::hash(jpeg, QCryptographicHash::Sha256)));
        q.addBindValue(jpeg);
    }
    return q.exec();
}

void HubStore::log(bool security, const QString &event, const QString &actor, const QString &target)
{
    // Bounded operational history. No passwords, codes, addresses, session
    // secrets or arbitrary request payloads are ever written to these tables.
    const QString table = security ? "security_events" : "connection_logs";
    QSqlQuery q(db);
    if (!q.prepare("INSERT INTO " + table + "(event,actor,target) VALUES(?,?,?)")) return;
    q.addBindValue(event);
    q.addBindValue(actor);
    q.addBindValue(target);
    if (q.exec() && q.lastInsertId().toLongLong() % 128 == 0)
        q.exec("DELETE FROM " + table + " WHERE seq <= (SELECT MAX(seq)-10000 FROM " + table + ")");
}
