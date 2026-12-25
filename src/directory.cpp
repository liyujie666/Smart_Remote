#include "directory.h"
#include "punch.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkProxy>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSslConfiguration>
#include <QThreadPool>
#include <QTimer>
#include <openssl/crypto.h>
#include <openssl/evp.h>

namespace {
constexpr int LineLimit = 65536;
constexpr int DbLimit = 16 * 1024 * 1024;
constexpr int UserLimit = 512;
constexpr int DeviceLimit = 64;
constexpr int Iterations = 600000;
constexpr int HeartbeatMs = 35000;

QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex()); }

QByteArray binary(const QString &s)
{
    if (s.size() != 64) return {};
    const auto bytes = QByteArray::fromHex(s.toLatin1());
    return bytes.size() == 32 && hex(bytes) == s ? bytes : QByteArray();
}

bool validUser(const QString &user)
{
    static const QRegularExpression re(R"(\A[a-z0-9_.-]{3,32}\z)");
    return re.match(user).hasMatch();
}

bool validName(const QString &name)
{
    static const QRegularExpression unsafe(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}<>&])");
    return !name.isEmpty() && name.size() <= 48 && name == name.trimmed()
        && name.isValidUtf16() && !unsafe.match(name).hasMatch();
}

struct AccountRecord {
    QByteArray salt, digest;
    QMap<QString, QString> devices; // public device id -> display name
};

struct Database {
    QString path;
    std::unique_ptr<QLockFile> lock;
    QMap<QString, AccountRecord> accounts;

    bool open(const QString &file)
    {
        accounts.clear();
        lock = std::make_unique<QLockFile>(file + ".lock");
        if (!lock->tryLock()) return false;
        path = file;
        QFile input(file);
        if (!input.exists()) return save();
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
            accounts.insert(i.key(), a);
        }
        return true;
    }

    bool save() const
    {
        QJsonObject users;
        for (auto i = accounts.cbegin(); i != accounts.cend(); ++i) {
            QJsonObject entries;
            for (auto j = i->devices.cbegin(); j != i->devices.cend(); ++j)
                entries.insert(j.key(), j.value());
            users.insert(i.key(), QJsonObject{{"salt", hex(i->salt)}, {"digest", hex(i->digest)},
                                              {"devices", entries}});
        }
        const auto data = QJsonDocument(QJsonObject{{"format", 1}, {"iterations", Iterations},
                                                   {"accounts", users}}).toJson(QJsonDocument::Compact);
        QSaveFile output(path);
        if (data.size() > DbLimit || !output.open(QIODevice::WriteOnly)) return false;
#ifdef Q_OS_UNIX
        if (!output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) return false;
#endif
        return output.write(data) == data.size() && output.commit();
    }

    bool update(const QString &user, const AccountRecord &a)
    {
        const auto backup = accounts;
        accounts.insert(user, a);
        if (save()) return true;
        accounts = backup;
        return false;
    }
};

class Peer final : public QSslSocket {
public:
    using QSslSocket::QSslSocket;
    QString user, id, name, pub, sid;
    QDeadlineTimer expiry{15000}, rateWindow;
    int messages = 0;
    bool checking = false, closing = false;

    void send(const QJsonObject &msg)
    {
        if (closing || !isEncrypted()) return;
        const auto data = QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';
        if (bytesToWrite() + encryptedBytesToWrite() > 4 * LineLimit || write(data) != data.size()) {
            closing = true;
            expiry = QDeadlineTimer(0);
            abort();
        }
    }

    void fail(const QString &reason)
    {
        send({{"op", "fatal"}, {"message", reason}});
        closing = true;
        expiry = QDeadlineTimer(1500);
        disconnectFromHost();
    }

    void errorReply(const QString &message) { send({{"op", "error"}, {"message", message}}); }
};

struct Call {
    Peer *host = nullptr, *viewer = nullptr;
    QString stage = "lan";
    QDeadlineTimer timeout{6000};
    QByteArray punchKey, room;
    bool announced = false, hostUp = false, viewerUp = false;

    void both(const QJsonObject &msg) const
    {
        host->send(msg);
        viewer->send(msg);
    }
};

struct Attempts {
    int count = 0;
    QDeadlineTimer until{60000};
};

bool validLan(const QJsonArray &list, const Call &call)
{
    if (list.size() > 16) return false;
    for (const auto item : list) {
        const QHostAddress address(item.toString());
        if (address.protocol() != QAbstractSocket::IPv4Protocol || address.toString() != item.toString())
            return false;
        if (address.isLoopback() && call.host->peerAddress().isLoopback()
            && call.viewer->peerAddress().isLoopback()) continue;
        const auto v = address.toIPv4Address();
        if ((v >> 24) != 10 && (v >> 20) != 0xac1 && (v >> 16) != 0xc0a8 && (v >> 16) != 0xa9fe)
            return false;
    }
    return true;
}
}

struct Directory::Impl {
    Directory &owner;
    RelayServer &relay;
    PunchServer &punch;
    Database db;
    QSslConfiguration tls;
    bool configured = false;
    QThreadPool workers;
    int jobs = 0;
    QTimer sweep;
    QHash<QString, Attempts> attempts;
    QSet<Peer *> peers;
    QHash<QString, Peer *> online;
    QHash<QString, Call> calls;

    Impl(Directory &server, RelayServer &router, PunchServer &rendezvous)
        : owner(server), relay(router), punch(rendezvous)
    {
        workers.setMaxThreadCount(2);
        connect(&sweep, &QTimer::timeout, &owner, [this] { tick(); });
    }

    ~Impl()
    {
        workers.waitForDone();
        for (const auto &sid : calls.keys()) end(sid, nullptr, "服务器已关闭。");
        for (auto *p : std::as_const(peers)) {
            p->disconnect();
            p->abort();
        }
    }

    void broadcast(const QString &user)
    {
        const auto &devices = db.accounts.constFind(user)->devices;
        QJsonArray list;
        QList<Peer *> recipients;
        for (auto i = devices.cbegin(); i != devices.cend(); ++i) {
            auto *p = online.value(user + '/' + i.key());
            if (p) recipients.append(p);
            list.append(QJsonObject{{"id", i.key()}, {"name", i.value()}, {"online", p != nullptr}});
        }
        const QJsonObject msg{{"op", "devices"}, {"list", list}};
        for (auto *p : recipients) p->send(msg);
    }

    void drop(Peer *p)
    {
        if (!peers.remove(p)) return;
        if (!p->user.isEmpty()) {
            if (!p->sid.isEmpty()) end(p->sid, p, "对方已离线。");
            online.remove(p->user + '/' + p->id);
            broadcast(p->user);
        }
        p->abort();
        p->deleteLater();
    }

    void tick()
    {
        for (auto *p : peers.values())
            if (p->expiry.hasExpired()) drop(p);
        attempts.removeIf([](const auto &it) { return it.value().until.hasExpired(); });
        for (const auto &sid : calls.keys()) {
            auto &call = calls.find(sid).value();
            if (!call.timeout.hasExpired()) continue;
            if (call.stage == "relay") end(sid, nullptr, "中继连接超时。");
            else advance(sid, call);
        }
    }

    void read(Peer *p)
    {
        if (!peers.contains(p) || !p->isEncrypted()) return;
        while (!p->closing && p->canReadLine()) {
            if (p->rateWindow.hasExpired()) {
                p->rateWindow = QDeadlineTimer(10000);
                p->messages = 0;
            }
            if (++p->messages > 64) return p->fail("消息过于频繁。");
            const auto line = p->readLine(LineLimit + 2);
            if (!line.endsWith('\n')) return p->fail("消息过长。");
            const auto msg = QJsonDocument::fromJson(line).object();
            if (msg.isEmpty()) return p->fail("消息格式错误。");
            if (p->user.isEmpty()) {
                if (p->checking || msg["op"] != "login") return p->fail("请先登录。");
                login(p, msg);
            } else {
                dispatch(p, msg);
            }
        }
        if (!p->closing && p->bytesAvailable() >= LineLimit) p->fail("消息过长。");
    }

    void login(Peer *p, const QJsonObject &msg)
    {
        const auto user = msg["user"].toString().toLower();
        const auto password = msg["password"].toString();
        const auto token = binary(msg["token"].toString());
        const auto pub = binary(msg["pub"].toString());
        const bool create = msg["create"].toBool();
        p->name = msg["name"].toString().trimmed();
        if (!validUser(user) || !validName(p->name) || !msg["create"].isBool()
            || password.size() < 10 || password.size() > 128 || password.trimmed().isEmpty()
            || !password.isValidUtf16() || token.isEmpty() || token == QByteArray(32, 0)
            || pub.isEmpty() || pub == QByteArray(32, 0))
            return p->fail("请检查账号、密码、设备名称和设备凭据。");
        if (create && !owner.registrationOpen) return p->fail("服务器已关闭注册。");
        if (create && owner.registrationLocalOnly && p->peerAddress() != p->localAddress())
            return p->fail("请先在服务器所在电脑注册，再在此设备登录。");
        const auto ip = "ip:" + p->peerAddress().toString();
        if (jobs >= 6 || attempts.size() >= 4096 || attempts.value(ip).count >= 24
            || attempts.value(user).count >= 8)
            return p->fail("登录过于频繁，请稍后重试。");
        ++attempts[ip].count;
        ++attempts[user].count;
        p->checking = true;
        p->pub = hex(pub);
        p->id = hex(QCryptographicHash::hash(token + pub, QCryptographicHash::Sha256));

        // Do the same work for missing users. Only the event thread accesses
        // the database or online state, including races between two signups.
        const auto existing = db.accounts.constFind(user);
        const auto salt = create || existing == db.accounts.cend() ? relay::nonce() : existing->salt;
        ++jobs;
        workers.start([this, guard = QPointer<Peer>(p), ip, user, create, salt,
                       bytes = password.toUtf8()]() mutable {
            QByteArray digest(32, 0);
            const bool ok = PKCS5_PBKDF2_HMAC(bytes.constData(), int(bytes.size()),
                reinterpret_cast<const unsigned char *>(salt.constData()), int(salt.size()),
                Iterations, EVP_sha256(), int(digest.size()),
                reinterpret_cast<unsigned char *>(digest.data())) == 1;
            OPENSSL_cleanse(bytes.data(), size_t(bytes.size()));
            QMetaObject::invokeMethod(&owner, [this, guard, ip, user, create, salt, digest, ok] {
                --jobs;
                if (!guard || !peers.contains(guard) || guard->closing
                    || guard->state() != QAbstractSocket::ConnectedState) return;
                if (!ok) return guard->fail("密码验证组件不可用。");
                if (authenticate(guard, user, create, salt, digest)) {
                    attempts.remove(user);
                    if (auto it = attempts.find(ip); it != attempts.end() && !create && it->count > 0)
                        --it->count;
                }
            }, Qt::QueuedConnection);
        });
    }

    bool authenticate(Peer *p, const QString &user, bool create,
                      const QByteArray &salt, const QByteArray &digest)
    {
        auto account = db.accounts.value(user);
        QString error;
        if (create) {
            if (!owner.registrationOpen) error = "服务器已关闭注册。";
            else if (!account.digest.isEmpty()) error = "该账号已注册。";
            else if (db.accounts.size() >= UserLimit) error = "服务器账号数已达上限。";
            account.salt = salt;
            account.digest = digest;
        } else if (account.salt != salt || account.digest.size() != digest.size()
                   || CRYPTO_memcmp(account.digest.constData(), digest.constData(), digest.size()) != 0) {
            error = "账号或密码错误。";
        }
        if (error.isEmpty()) {
            if (online.contains(user + '/' + p->id))
                error = "本设备已登录，请关闭重复运行的客户端。";
            else if (!account.devices.contains(p->id) && account.devices.size() >= DeviceLimit)
                error = "设备数已达上限，请先移除离线设备。";
            else if (account.devices.value(p->id) != p->name) {
                account.devices.insert(p->id, p->name);
                if (!db.update(user, account)) error = "无法保存账号或设备信息。";
            }
        }
        if (!error.isEmpty()) {
            p->fail(error);
            return false;
        }
        p->user = user;
        p->expiry = QDeadlineTimer(HeartbeatMs);
        online.insert(user + '/' + p->id, p);
        p->send({{"op", "welcome"}, {"id", p->id}, {"user", user}});
        broadcast(user);
        return true;
    }

    void dispatch(Peer *p, const QJsonObject &msg)
    {
        const auto op = msg["op"].toString();
        const auto id = msg["id"].toString();
        if (op == "ping") {
            p->expiry = QDeadlineTimer(HeartbeatMs);
            return p->send({{"op", "pong"}});
        }
        if (op == "remove") {
            auto a = db.accounts.value(p->user);
            if (online.contains(p->user + '/' + id) || !a.devices.remove(id))
                return p->errorReply("只能移除本账号的离线设备。");
            if (!db.update(p->user, a)) return p->errorReply("无法保存设备列表。");
            return broadcast(p->user);
        }
        if (op == "call") {
            auto *host = online.value(p->user + '/' + id);
            if (!host || host == p || host->closing) return p->errorReply("请连接本账号的其他在线设备。");
            if (!p->sid.isEmpty() || !host->sid.isEmpty()) return p->errorReply("设备正忙，请稍后再试。");
            const auto sid = hex(relay::nonce());
            const auto secret = hex(relay::nonce());
            p->sid = host->sid = sid;
            Call call;
            call.host = host;
            call.viewer = p;
            calls.insert(sid, call);
            for (auto *peer : {host, p}) {
                const auto *other = peer == host ? p : host;
                peer->send({{"op", "begin"}, {"sid", sid}, {"host", peer == host},
                            {"id", other->id}, {"name", other->name}, {"pub", other->pub},
                            {"observed", other->peerAddress().toString()}, {"secret", secret}});
            }
            return;
        }
        if (op != "end" && op != "lan" && op != "ready" && op != "next" && op != "connected")
            return p->fail("不支持的消息。");
        const auto sid = msg["sid"].toString();
        if (binary(sid).isEmpty()) return p->fail("无效的会话编号。");
        if (sid != p->sid) return; // late fallback / close of a previous attempt
        auto &call = calls.find(sid).value();
        if (op == "end") return end(sid, p, "对方已结束连接。");
        if (call.stage == "committed") return;
        if (op == "lan") {
            if (call.stage != "lan") return;
            const int port = msg["port"].toInt(-1);
            const auto addresses = msg["addresses"].toArray();
            if (p != call.host || call.announced || !msg["addresses"].isArray()
                || port < 0 || port > 65535 || !validLan(addresses, call))
                return end(sid, nullptr, "无效的局域网地址。");
            call.announced = true;
            return call.viewer->send({{"op", "lan"}, {"sid", sid}, {"addresses", addresses}, {"port", port}});
        }
        if (op == "ready") {
            if (call.stage != "relay") return;
            if (p != call.host || call.announced) return end(sid, nullptr, "中继注册状态错误。");
            call.announced = true;
            return call.viewer->send({{"op", "ready"}, {"sid", sid}});
        }
        const auto stage = msg["stage"].toString();
        if (stage != "lan" && stage != "p2p" && stage != "relay") return p->fail("无效的连接方式。");
        if (stage != call.stage) return;
        if (op == "next") {
            if (stage == "relay") return end(sid, nullptr, "中继连接失败。");
            return advance(sid, call);
        }
        // Commit only after both endpoints verified TLS for the SAME route.
        if (!call.announced) return end(sid, nullptr, "连接状态错误。");
        (p == call.host ? call.hostUp : call.viewerUp) = true;
        if (call.hostUp && call.viewerUp) {
            call.stage = "committed";
            call.timeout = QDeadlineTimer::Forever;
            call.both({{"op", "commit"}, {"sid", sid}});
        }
    }

    void advance(const QString &sid, Call &call)
    {
        call.hostUp = call.viewerUp = false;
        if (call.stage == "lan") {
            call.stage = "p2p";
            call.announced = true;
            call.timeout = QDeadlineTimer(8000);
            call.punchKey = relay::nonce();
            punch.allow(call.punchKey);
            call.both({{"op", "punch"}, {"sid", sid}, {"key", hex(call.punchKey)}});
        } else {
            punch.remove(call.punchKey);
            call.punchKey.clear();
            call.stage = "relay";
            call.announced = false;
            call.timeout = QDeadlineTimer(15000);
            call.room = relay::nonce();
            const auto ticket = relay::nonce();
            relay.allow(call.room, ticket);
            QJsonObject offer{{"op", "relay"}, {"sid", sid}, {"room", hex(call.room)},
                              {"port", int(relay.serverPort())}};
            call.viewer->send(offer);
            offer.insert("key", hex(ticket));
            call.host->send(offer);
        }
    }

    void end(QString sid, Peer *initiator, const QString &message)
    {
        const auto call = calls.take(sid);
        if (!call.room.isEmpty()) relay.remove(call.room);
        if (!call.punchKey.isEmpty()) punch.remove(call.punchKey);
        for (auto *p : {call.host, call.viewer}) {
            p->sid.clear();
            if (p != initiator) p->send({{"op", "end"}, {"sid", sid}, {"message", message}});
        }
    }
};

Directory::Directory(RelayServer &relay, PunchServer &punch)
    : d(std::make_unique<Impl>(*this, relay, punch))
{
    setProxy(QNetworkProxy::NoProxy);
}

Directory::~Directory() { close(); }

bool Directory::setup(QString dbFile, QSslCertificate cert, QSslKey key)
{
    if (d->configured || dbFile.isEmpty() || cert.isNull() || key.isNull()
        || !QSslSocket::supportsSsl() || !d->db.open(dbFile)) return false;
    d->tls = QSslConfiguration::defaultConfiguration();
    d->tls.setProtocol(QSsl::TlsV1_3);
    d->tls.setLocalCertificate(cert);
    d->tls.setPrivateKey(key);
    // The client pins our certificate. Application login authenticates the client.
    d->tls.setPeerVerifyMode(QSslSocket::VerifyNone);
    d->configured = true;
    d->sweep.start(1000);
    return true;
}

void Directory::incomingConnection(qintptr fd)
{
    auto *p = new Peer(this);
    p->setProxy(QNetworkProxy::NoProxy);
    if (!p->setSocketDescriptor(fd) || !d->configured || d->peers.size() >= 256) {
        delete p;
        return;
    }
    p->setReadBufferSize(2 * LineLimit);
    p->setSslConfiguration(d->tls);
    d->peers.insert(p);
    connect(p, &QSslSocket::readyRead, p, [this, p] { d->read(p); });
    // A write can fail inside a broadcast. Defer removal until the current
    // transition has finished touching the call and online maps.
    connect(p, &QSslSocket::disconnected, p, [this, p] { d->drop(p); }, Qt::QueuedConnection);
    p->startServerEncryption();
}
