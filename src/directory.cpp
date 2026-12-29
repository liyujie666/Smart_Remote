#include "directory.h"
#include "hubstore.h"
#include "punch.h"
#include "relayprotocol.h"
#include "relayserver.h"
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QNetworkProxy>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QSslConfiguration>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <openssl/crypto.h>
#include <openssl/evp.h>

namespace {
constexpr int LineLimit = 65536;
constexpr int HeartbeatMs = 35000;
constexpr int MaxControllers = 4;

QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex()); }

QByteArray binary(const QString &s)
{
    if (s.size() != 64) return {};
    const auto bytes = QByteArray::fromHex(s.toLatin1());
    return bytes.size() == 32 && hex(bytes) == s ? bytes : QByteArray();
}

class Peer final : public QSslSocket {
public:
    using QSslSocket::QSslSocket;
    QString user, id, name, pub;
    QSet<QString> sessions;
    QString installation, number, offer;
    DeviceInfo info;
    // Capabilities belong to this authenticated connection only. A new
    // connection (including a saved login) must declare them again.
    QString platform;
    bool canHost = true, multiHost = false;
    QByteArray code, lastCode;
    QDeadlineTimer codeDeadline;
    bool accepting = false, manualBusy = false;
    bool cards = false, keepName = false, rememberLogin = false;
    bool busy() const { return !sessions.isEmpty() || manualBusy; }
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

    void fail(const QString &reason, const QString &code = {})
    {
        QJsonObject reply{{"op", "fatal"}, {"message", reason}};
        if (!code.isEmpty()) reply["code"] = code;
        send(reply);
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
    bool assistance = false, controlGranted = false, updateReserved = false;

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

struct UpdateLogin {
    QByteArray digest;
    QString installation, number;
    QDeadlineTimer expires;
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
    HubStore db;
    QHash<QString, Peer *> byNumber;
    QSslConfiguration tls;
    bool configured = false;
    QThreadPool workers;
    int jobs = 0;
    QTimer sweep;
    QDeadlineTimer nextPurge{3600000};
    QHash<QString, Attempts> attempts;
    QSet<Peer *> peers;
    QHash<QString, Peer *> online;
    QHash<QString, UpdateLogin> updateLogins;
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

    // Joining is distinct from being idle. A host with free slots still
    // cannot initiate a call, advertise an assistance code or be renamed.
    struct HostStatus {
        bool busy;
        int controllers = 0;
    };

    HostStatus status(const Peer *p) const
    {
        HostStatus result{p->manualBusy || p->sessions.size() >= MaxControllers};
        for (const auto &sid : p->sessions) {
            const auto call = calls.constFind(sid);
            if (call == calls.cend() || call->host != p || !call->controlGranted) {
                result.busy = true;
                continue;
            }
            ++result.controllers;
            if (!p->multiHost || call->assistance || call->updateReserved)
                result.busy = true;
        }
        return result;
    }

    void broadcast(const QString &user, Peer *only = nullptr)
    {
        const auto &devices = db.accounts().constFind(user)->devices;
        const auto tags = db.coverTags(user);
        const auto details = db.deviceDetails(user);
        QJsonArray list;
        QList<Peer *> recipients;
        for (auto i = devices.cbegin(); i != devices.cend(); ++i) {
            auto *p = online.value(user + '/' + i.key());
            if (p && (!only || only == p)) recipients.append(p);
            auto row = details.value(i.key());
            row["id"] = i.key();
            row["name"] = i.value();
            row["online"] = p != nullptr;
            row["busy"] = false;
            if (p) {
                const auto state = status(p);
                row["busy"] = state.busy;
                if (p->multiHost) row["controllers"] = state.controllers;
                row["platform"] = p->platform;
                row["canHost"] = p->canHost;
            }
            if (tags.contains(i.key())) row["cover"] = tags.value(i.key());
            list.append(row);
        }
        const QJsonObject msg{{"op", "devices"}, {"list", list}};
        for (auto *p : recipients) p->send(msg);
    }

    void presence(Peer *p)
    {
        if ((p->multiHost || !p->number.isEmpty()) && peers.contains(p)) broadcast(p->user);
    }

    void drop(Peer *p)
    {
        if (!peers.remove(p)) return;
        if (!p->user.isEmpty()) {
            online.remove(p->user + '/' + p->id);
            if (!p->number.isEmpty()) byNumber.remove(p->number);
            for (const auto &sid : p->sessions.values()) end(sid, p, "对方已离线。");
            broadcast(p->user);
        }
        p->abort();
        p->deleteLater();
    }

    void tick()
    {
        if (nextPurge.hasExpired()) {
            db.purgeLogins(owner.loginLifetimeMs);
            nextPurge = QDeadlineTimer(3600000);
        }
        for (auto *p : peers.values())
            if (p->expiry.hasExpired()) drop(p);
        attempts.removeIf([](const auto &it) { return it.value().until.hasExpired(); });
        updateLogins.removeIf([](const auto &it) { return it.value().expires.hasExpired(); });
        for (auto *p : std::as_const(byNumber))
            if (!p->closing && p->accepting && !p->busy() && p->codeDeadline.hasExpired())
                issue(p);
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
                if (p->checking || (msg["op"] != "login" && msg["op"] != "resumeUpdate" && msg["op"] != "resumeLogin"))
                    return p->fail("请先登录。");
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
        const bool resume = msg["op"] == "resumeLogin" || msg["op"] == "resumeUpdate";
        // Older desktop clients send neither field. Reject malformed values
        // instead of silently upgrading e.g. the string "false" to a host.
        static const QRegularExpression platformName(R"(\A[A-Za-z][A-Za-z0-9_.-]{0,31}\z)");
        p->platform = msg.contains("platform") ? msg["platform"].toString() : QStringLiteral("windows");
        if (!platformName.match(p->platform).hasMatch() ||
            (msg.contains("canHost") && !msg["canHost"].isBool()) ||
            (msg.contains("multiHost") && !msg["multiHost"].isBool()))
            return p->fail("无效的设备平台或被控能力。");
        p->platform = p->platform.toLower();
        const bool mobile = p->platform == "android" || p->platform == "ios" || p->platform == "harmonyos";
        p->canHost = !mobile && msg["canHost"].toBool(true);
        p->multiHost = p->canHost && p->platform == "windows" && msg["multiHost"].toBool();
        if (msg.contains("installation")) {
            const auto credential = binary(msg["installation"].toString());
            if (credential.isEmpty() || credential == QByteArray(32, 0))
                return p->fail("本机设备凭据无效。");
            p->installation = hex(QCryptographicHash::hash(credential, QCryptographicHash::Sha256));
        }
        if (msg.contains("deviceType") || msg.contains("deviceKey")) {
            const auto type = msg["deviceType"].toString();
            if (type != "computer" && type != "phone" && type != "tablet")
                return p->fail("设备类型无效。");
            p->info.details = {{"platform", p->platform}, {"deviceType", type}};
            for (const auto field : {"brand", "model", "system"}) {
                if (!msg.contains(field)) continue;
                const auto value = msg[field].toString();
                if (!HubStore::validName(value)) return p->fail("设备信息无效。");
                p->info.details[field] = value;
            }
            if (msg.contains("deviceKey")) {
                const auto key = binary(msg["deviceKey"].toString());
                if (key.isEmpty() || key == QByteArray(32, 0) || p->installation.isEmpty())
                    return p->fail("设备标识无效。");
                p->info.locator = hex(QCryptographicHash::hash(
                    user.toUtf8() + '/' + p->platform.toUtf8() + '/' + key, QCryptographicHash::Sha256));
            }
        }
        p->name = msg["name"].toString().trimmed();
        p->cards = msg["deviceCards"].toBool();
        p->keepName = p->cards && msg["keepName"].toBool();
        if (!HubStore::validUser(user) || !HubStore::validName(p->name) || !msg["create"].isBool()
            || (!resume && (password.size() < 10 || password.size() > 128 || password.trimmed().isEmpty()
                            || !password.isValidUtf16())) || token.isEmpty() || token == QByteArray(32, 0)
            || pub.isEmpty() || pub == QByteArray(32, 0))
            return p->fail("请检查账号、密码、设备名称和设备凭据。");
        p->pub = hex(pub);
        p->id = hex(QCryptographicHash::hash(token + pub, QCryptographicHash::Sha256));
        if (msg["op"] == "resumeUpdate") return resumeUpdateLogin(p, user, msg);
        if (msg["op"] == "resumeLogin") return resumeLogin(p, user, msg);
        p->rememberLogin = msg["rememberLogin"].toBool() && !p->installation.isEmpty() && owner.loginLifetimeMs > 0;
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

        // Do the same work for missing users. Only the event thread accesses
        // the database or online state, including races between two signups.
        const auto existing = db.accounts().constFind(user);
        const auto salt = create || existing == db.accounts().cend() ? relay::nonce() : existing->salt;
        ++jobs;
        workers.start([this, guard = QPointer<Peer>(p), ip, user, create, salt,
                       bytes = password.toUtf8()]() mutable {
            QByteArray digest(32, 0);
            const bool ok = PKCS5_PBKDF2_HMAC(bytes.constData(), int(bytes.size()),
                reinterpret_cast<const unsigned char *>(salt.constData()), int(salt.size()),
                HubStore::Iterations, EVP_sha256(), int(digest.size()),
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

    bool alreadyOnline(Peer *p, const QString &user) const
    {
        return online.contains(user + '/' + p->id) ||
            (!p->installation.isEmpty() && std::any_of(byNumber.cbegin(), byNumber.cend(),
                [p](const Peer *peer) { return peer->installation == p->installation; }));
    }

    bool authenticate(Peer *p, const QString &user, bool create,
                      const QByteArray &salt, const QByteArray &digest)
    {
        auto account = db.accounts().value(user);
        QByteArray ticket;
        QString error;
        if (create) {
            if (!owner.registrationOpen) error = "服务器已关闭注册。";
            else if (!account.digest.isEmpty()) error = "该账号已注册。";
            else if (db.accounts().size() >= HubStore::UserLimit) error = "服务器账号数已达上限。";
            account.salt = salt;
            account.digest = digest;
        } else if (account.salt != salt || account.digest.size() != digest.size()
                   || CRYPTO_memcmp(account.digest.constData(), digest.constData(), digest.size()) != 0) {
            error = "账号或密码错误。";
        }
        if (error.isEmpty()) {
            // Only a successful password login may replace an offline row.
            // Never match a model, a display name, or a partial identity.
            auto previous = db.previousIdentity(user, p->info.locator);
            if (previous == p->id) previous.clear();
            const auto retiring = user + '/' + previous;
            if (alreadyOnline(p, user) || online.contains(retiring) || updateLogins.contains(retiring))
                error = "本设备已登录，请关闭重复运行的客户端。";
            else if (previous.isEmpty() && !account.devices.contains(p->id) && account.devices.size() >= HubStore::DeviceLimit)
                error = "设备数已达上限，请先移除离线设备。";
            else {
                if (!previous.isEmpty()) {
                    const auto oldName = account.devices.take(previous);
                    if (p->keepName) p->name = oldName;
                }
                // An unchanged sign-in field must not undo a rename made while offline.
                if (p->keepName && account.devices.contains(p->id))
                    p->name = account.devices.value(p->id);
                account.devices.insert(p->id, p->name);
                if (p->rememberLogin) ticket = relay::nonce();
                const auto loginDigest = ticket.isEmpty() ? QByteArray{} :
                    QCryptographicHash::hash(ticket, QCryptographicHash::Sha256);
                if (!db.enroll(user, account, p->id, p->installation, p->number,
                               loginDigest, owner.loginLifetimeMs, p->info, previous))
                    error = "无法保存账号或设备信息。";
            }
        }
        if (!error.isEmpty()) {
            db.log(true, "login_failed", user);
            p->fail(error);
            return false;
        }
        welcome(p, user, ticket);
        return true;
    }

    void welcome(Peer *p, const QString &user, const QByteArray &ticket = {})
    {
        updateLogins.remove(user + '/' + p->id);
        p->user = user;
        p->expiry = QDeadlineTimer(HeartbeatMs);
        online.insert(user + '/' + p->id, p);
        if (!p->number.isEmpty()) byNumber.insert(p->number, p);
        QJsonObject reply{{"op", "welcome"}, {"id", p->id}, {"user", user}, {"number", p->number},
                          {"deviceCards", p->cards}, {"name", p->name}, {"savedLogin", true}, {"feedback", true},
                          {"updatePort", int(relay.serverPort())}, {"updateLogin", p->canHost && !p->number.isEmpty()}};
        if (!ticket.isEmpty()) reply["loginTicket"] = hex(ticket);
        if (p->multiHost) reply["multiHost"] = true;
        p->send(reply);
        broadcast(user);
    }

    void resumeLogin(Peer *p, const QString &user, const QJsonObject &msg)
    {
        if (!allow("login:" + p->peerAddress().toString(), 60))
            return p->fail("自动登录过于频繁，请稍后重试。", "loginRetry");
        const auto ticket = binary(msg["loginTicket"].toString());
        if (msg["create"].toBool() || msg.contains("password") || ticket.isEmpty() || p->installation.isEmpty())
            return p->fail("自动登录凭据无效，请重新登录。", "loginInvalid");
        if (alreadyOnline(p, user)) return p->fail("本设备已登录，请关闭重复运行的客户端。", "loginRetry");
        // The device must still be enrolled. Offline renames are authoritative.
        p->name = db.accounts().value(user).devices.value(p->id);
        const auto next = relay::nonce();
        const auto result = p->name.isEmpty() ? HubStore::LoginResult::Invalid :
            db.rotateLogin(user, p->id, p->installation,
                           QCryptographicHash::hash(ticket, QCryptographicHash::Sha256),
                           QCryptographicHash::hash(next, QCryptographicHash::Sha256), owner.loginLifetimeMs, p->number);
        if (result == HubStore::LoginResult::Unavailable)
            return p->fail("账号服务暂时不可用，请稍后重试。", "loginRetry");
        if (result != HubStore::LoginResult::Accepted)
            return p->fail("自动登录已过期或失效，请输入密码。", "loginInvalid");
        // A resumed client may publish details for its own enrollment only.
        // On conflict leave the existing row untouched and keep the rotated ticket usable.
        db.saveDetails(user, p->id, p->info);
        welcome(p, user, next);
    }

    void resumeUpdateLogin(Peer *p, const QString &user, const QJsonObject &msg)
    {
        // Never enroll a device, change its name, or displace a live login.
        const auto id = user + '/' + p->id;
        const auto it = updateLogins.constFind(id);
        const auto token = binary(msg["ticket"].toString());
        const auto digest = QCryptographicHash::hash(token, QCryptographicHash::Sha256);
        if (!allow("resume:" + p->peerAddress().toString(), 24) || token.isEmpty() ||
            msg["create"].toBool() || msg.contains("password") || it == updateLogins.cend() ||
            it->expires.hasExpired() || it->installation != p->installation ||
            CRYPTO_memcmp(it->digest.constData(), digest.constData(), digest.size()) != 0 ||
            online.contains(id) || byNumber.contains(it->number) ||
            db.accounts().value(user).devices.value(p->id) != p->name)
            return p->fail("更新登录凭据已失效，请手动登录。");
        p->number = it->number;
        welcome(p, user); // consumes the ticket on the directory event thread
    }

    void prepareUpdate(Peer *p, const QJsonObject &msg)
    {
        const bool legacy = msg["op"] == "updateRoom";
        const auto sid = msg["sid"].toString();
        const auto call = calls.constFind(sid);
        const bool host = p->sessions.size() == 1 && p->sessions.contains(sid) && call != calls.cend() &&
            call->stage == "committed" && call->host == p;
        const bool manual = sid.isEmpty() && p->sessions.isEmpty() && p->manualBusy;
        const bool reserve = legacy || msg.contains("room") || msg.contains("key");
        const auto room = binary(msg["room"].toString());
        const auto key = binary(msg["key"].toString());
        const auto request = binary(msg["request"].toString());
        bool ok = p->canHost && (host || (manual && !reserve)) && (legacy || !request.isEmpty()) &&
            !p->number.isEmpty() && allow("update:" + p->user, 6);
        if (ok && reserve) {
            ok = host && !call->updateReserved && !room.isEmpty() && !key.isEmpty() &&
                relay.reserveUpdate(room, key);
        }
        QJsonObject reply{{"op", legacy ? "updateRoom" : "prepareUpdate"}, {"sid", sid},
                          {"accepted", ok}, {"request", hex(request)}};
        if (ok) {
            if (host) calls[sid].updateReserved = true;
            const auto ticket = legacy ? relay::legacyUpdateLogin(room, key) : relay::nonce();
            updateLogins.insert(p->user + '/' + p->id, {
                QCryptographicHash::hash(ticket, QCryptographicHash::Sha256), p->installation,
                p->number, QDeadlineTimer(qBound(1, owner.updateLoginLifetimeMs, 120000))});
            if (!legacy) reply["ticket"] = hex(ticket);
        }
        p->send(reply);
        if (ok && host && p->multiHost) presence(p);
    }

    bool allow(const QString &key, int limit, int windowMs = 60000)
    {
        if (attempts.size() >= 4096) return false;
        auto &entry = attempts[key];
        if (entry.count == 0 || entry.until.hasExpired()) entry = {0, QDeadlineTimer(windowMs)};
        return ++entry.count <= limit;
    }

    static void invalidate(Peer *p)
    {
        if (!p->code.isEmpty()) p->lastCode = p->code;
        p->code.clear();
        p->offer.clear();
    }

    void issue(Peer *p)
    {
        if (!p->canHost || !p->accepting || p->busy() || p->closing || !peers.contains(p)) return;
        invalidate(p);
        const auto lock = attempts.constFind("lock:" + p->number);
        if (lock != attempts.cend() && !lock->until.hasExpired()) {
            p->codeDeadline = lock->until;
            p->send({{"op", "code"}, {"retry", int(lock->until.remainingTime())}});
            return;
        }
        do {
            p->code = QByteArray::number(QRandomGenerator::system()->bounded(1000000)).rightJustified(6, '0');
        } while (p->code == p->lastCode);
        p->offer = hex(relay::nonce());
        p->codeDeadline = QDeadlineTimer(owner.codeLifetimeMs);
        p->send({{"op", "code"}, {"code", QString::fromLatin1(p->code)},
                 {"offer", p->offer}, {"ttl", owner.codeLifetimeMs}});
    }

    void assist(Peer *viewer, const QJsonObject &msg)
    {
        const auto number = msg["number"].toString();
        const auto code = msg["code"].toString();
        static const QRegularExpression device(R"(\A[1-9][0-9]{8}\z)"), digits(R"(\A[0-9]{6}\z)");
        if (!allow("assist:" + viewer->user, 12) ||
            !allow("source:" + viewer->peerAddress().toString(), 30))
            return viewer->errorReply("协助请求过于频繁，请稍后再试。");
        auto *host = byNumber.value(number);
        const auto failed = [this, viewer] {
            db.log(true, "assist_failed", viewer->id);
            viewer->errorReply("暂时无法连接，请核对设备 ID、最新验证码及对方的协助状态。");
        };
        if (!device.match(number).hasMatch() || !digits.match(code).hasMatch() ||
            !host || host == viewer || host->closing || !host->canHost || !host->accepting ||
            host->code.isEmpty() || host->codeDeadline.hasExpired() || host->busy() || viewer->busy())
            return failed();
        // The counter is shared across all callers. Refreshing or reconnecting
        // cannot clear a target's lockout. Never retain a failed guess.
        const auto key = "errors:" + number;
        if (CRYPTO_memcmp(host->code.constData(), code.toLatin1().constData(), 6) != 0) {
            if (!allow(key, 4, owner.codeLifetimeMs)) {
                attempts.remove(key);
                attempts.insert("lock:" + number, Attempts{0, QDeadlineTimer(owner.retryDelayMs)});
                db.log(true, "assist_locked", host->id);
                issue(host);
            }
            return failed();
        }
        attempts.remove(key);
        start(host, viewer, true);
    }

    void start(Peer *host, Peer *viewer, bool assistance)
    {
        // Ignore role fields on call, assist and subsequent route messages.
        // Neither path may reserve a session for a viewer-only target.
        if (!host->canHost) return viewer->errorReply("对方设备仅支持发起远控。");
        // Single event thread. Consume the offer before sending either begin.
        const auto offer = host->offer;
        invalidate(host);
        invalidate(viewer);
        const auto sid = hex(relay::nonce());
        const auto secret = hex(relay::nonce());
        viewer->sessions.insert(sid);
        host->sessions.insert(sid);
        Call call;
        call.host = host;
        call.viewer = viewer;
        call.assistance = assistance;
        calls.insert(sid, call);
        db.log(false, assistance ? "assist" : "call", viewer->id, host->id);
        for (auto *peer : {host, viewer}) {
            const auto *other = peer == host ? viewer : host;
            QJsonObject begin{{"op", "begin"}, {"sid", sid}, {"host", peer == host},
                              {"id", other->id}, {"name", other->name}, {"pub", other->pub},
                              {"observed", other->peerAddress().toString()}, {"secret", secret}};
            if (assistance) {
                begin["assist"] = true;
                begin["number"] = other->number;
                if (peer == host) begin["offer"] = offer;
            }
            peer->send(begin);
        }
        presence(host);
        if (viewer->user != host->user) presence(viewer);
    }

    void feedback(Peer *p, const QJsonObject &msg)
    {
        static const QRegularExpression requestFormat(R"(\A[0-9a-f]{32}\z)");
        // Allow ordinary multi-line text and tabs, but no terminal control codes.
        static const QRegularExpression controls(R"([\x00-\x08\x0b\x0c\x0e-\x1f\x7f-\x9f])");
        const auto request = msg["requestId"].toString();
        const auto kind = msg["kind"].toString();
        const auto text = msg["text"].toString();
        const bool validRequest = requestFormat.match(request).hasMatch();
        QJsonObject reply{{"op", "feedbackResult"}, {"requestId", validRequest ? request : QString{}}, {"ok", false}};
        if (!allow("feedback:" + p->user, 12))
            reply["error"] = "提交过于频繁，请稍后重试。";
        else if (!validRequest || (kind != "issue" && kind != "suggestion" && kind != "other"))
            reply["error"] = "反馈编号或类型无效。";
        else if (text.size() > 500 || text.trimmed().isEmpty() || !text.isValidUtf16() || controls.match(text).hasMatch())
            reply["error"] = "请输入有效的反馈内容，最多 500 个字符。";
        else {
            // Only the authenticated sender may receive this acknowledgement.
            // Never broadcast, log, or echo user-provided feedback.
            using Result = HubStore::FeedbackResult;
            switch (db.saveFeedback(p->user, p->id, request, kind, text)) {
            case Result::Saved: reply["ok"] = true; break;
            case Result::Conflict: reply["error"] = "反馈编号已使用，请重新提交。"; break;
            case Result::DailyLimit: reply["error"] = "每个账号 24 小时内最多提交 10 条反馈，请稍后再试。"; break;
            case Result::Full: reply["error"] = "反馈存储已满，请联系服务管理员。"; break;
            case Result::Unavailable: reply["error"] = "服务未能保存反馈，请稍后重试。"; break;
            }
        }
        p->send(reply);
    }

    void dispatch(Peer *p, const QJsonObject &msg)
    {
        const auto op = msg["op"].toString();
        const auto id = msg["id"].toString();
        if (op == "logout") {
            updateLogins.remove(p->user + '/' + p->id);
            const bool revoked = db.revokeLogin(p->user, p->id);
            p->send({{"op", "loggedOut"}, {"revoked", revoked}});
            p->closing = true;
            p->expiry = QDeadlineTimer(1500);
            p->disconnectFromHost();
            return;
        }
        if (op == "ping") {
            p->expiry = QDeadlineTimer(HeartbeatMs);
            if (msg["refresh"].toBool() && p->cards && allow("refresh:" + p->user, 20))
                broadcast(p->user, p);
            return p->send({{"op", "pong"}});
        }
        if (op == "feedback") return feedback(p, msg);
        if (op == "renameDevice" && p->cards) {
            const auto name = msg["name"].toString().trimmed();
            const auto key = p->user + '/' + id;
            auto *target = online.value(key);
            QString reason;
            if (!HubStore::validName(name)) reason = "请检查设备名称。";
            else if (!db.accounts().value(p->user).devices.contains(id)) reason = "设备已移除。";
            else if ((target && target->busy()) || updateLogins.contains(key))
                reason = "设备正在使用或更新，请稍后再试。";
            else if (!allow("rename:" + p->user, 30) || !db.renameDevice(p->user, id, name))
                reason = "未能保存设备名称，请稍后重试。";
            if (reason.isEmpty()) {
                if (target) target->name = name;
                broadcast(p->user);
            }
            return p->send({{"op", "renamed"}, {"id", id}, {"error", reason}});
        }
        // The authenticated session is the only authority for both the
        // account and the device allowed to write this thumbnail.
        if (op == "setCover" && p->cards) {
            const auto encoded = msg["jpeg"].toString().toLatin1();
            const auto jpeg = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
            const bool ok = msg["jpeg"].isString() && !msg.contains("id") &&
                (encoded.isEmpty() || (jpeg.size() >= 4 && jpeg.size() <= 40960 &&
                    jpeg.startsWith("\xff\xd8") && jpeg.endsWith("\xff\xd9") &&
                    allow("cover:" + p->user + '/' + p->id, 12))) &&
                db.setCover(p->user, p->id, jpeg);
            if (!ok) return p->send({{"op", "coverError"}});
            broadcast(p->user);
            return p->send({{"op", "coverSaved"}});
        }
        if (op == "getCover" && p->cards) {
            const auto jpeg = db.cover(p->user, id);
            return p->send({{"op", "cover"}, {"id", id}, {"jpeg", QString::fromLatin1(jpeg.toBase64())}});
        }
        if (op == "remove") {
            auto a = db.accounts().value(p->user);
            if (online.contains(p->user + '/' + id) || !a.devices.remove(id))
                return p->errorReply("只能移除本账号的离线设备。");
            if (!db.remove(p->user, id)) return p->errorReply("无法保存设备列表。");
            updateLogins.remove(p->user + '/' + id);
            return broadcast(p->user);
        }
        if (op == "manual" && !p->number.isEmpty()) {
            if (!msg["busy"].isBool()) return p->fail("无效的设备状态。");
            if (p->manualBusy != msg["busy"].toBool()) {
                p->manualBusy = msg["busy"].toBool();
                invalidate(p);
                if (!p->busy()) issue(p);
                presence(p);
            }
            return;
        }
        if (op == "offer" && !p->number.isEmpty()) {
            if (!msg["enabled"].isBool()) return p->fail("无效的协助状态。");
            p->accepting = msg["enabled"].toBool();
            invalidate(p);
            if (!p->accepting) return;
            if (!p->canHost) {
                p->accepting = false;
                return p->send({{"op", "offerDenied"}, {"message", "本设备不支持接收远程协助。"}});
            }
            if (!allow("refresh:" + p->number, 12)) {
                p->accepting = false;
                return p->send({{"op", "offerDenied"}, {"message", "刷新过于频繁，请稍后重新开启协助。"}});
            }
            return issue(p);
        }
        if (op == "assist" && !p->number.isEmpty()) return assist(p, msg);
        if (op == "call") {
            auto *host = online.value(p->user + '/' + id);
            if (!host || host == p || host->closing) return p->errorReply("请连接本账号的其他在线设备。");
            if (p->busy() || status(host).busy) return p->errorReply("设备正忙，请稍后再试。");
            if (!allow("call:" + p->user, 24)) return p->errorReply("请求过于频繁，请稍后重试。");
            return start(host, p, false);
        }
        if (op == "prepareUpdate" || op == "updateRoom") return prepareUpdate(p, msg);
        if (op != "end" && op != "lan" && op != "ready" && op != "next" && op != "connected"
            && op != "controlGranted")
            return p->fail("不支持的消息。");
        const auto sid = msg["sid"].toString();
        if (binary(sid).isEmpty()) return p->fail("无效的会话编号。");
        if (!p->sessions.contains(sid)) return; // late or unrelated signal
        auto &call = calls.find(sid).value();
        // A committed transport may be waiting for consent or view-only.
        // Only this call's host can report the local control grant.
        if (op == "controlGranted") {
            if (p == call.host && p->multiHost && call.stage == "committed" && !call.controlGranted) {
                call.controlGranted = true;
                presence(p);
            }
            return;
        }
        if (op == "end") {
            if (p == call.host && msg["reason"].toString() == "locked" && p->user == call.viewer->user)
                return end(sid, p, "电脑已锁屏，本次连接需要在电脑上确认。请先解锁后重试。");
            return end(sid, p, "对方已结束连接。");
        }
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
            db.log(false, "connected_" + call.stage, call.viewer->id, call.host->id);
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
        db.log(false, "end", call.viewer->id, call.host->id);
        for (auto *p : {call.host, call.viewer}) {
            p->sessions.remove(sid);
            if (p != initiator) p->send({{"op", "end"}, {"sid", sid}, {"message", message}});
            issue(p);
        }
        presence(call.host);
        if (call.viewer->user != call.host->user) presence(call.viewer);
    }
};

Directory::Directory(RelayServer &relay, PunchServer &punch)
    : d(std::make_unique<Impl>(*this, relay, punch))
{
    setProxy(QNetworkProxy::NoProxy);
}

Directory::~Directory() { close(); }

bool Directory::setup(QString dbFile, QSslCertificate cert, QSslKey key, bool requireExisting)
{
    if (d->configured || dbFile.isEmpty() || cert.isNull() || key.isNull()
        || !QSslSocket::supportsSsl() || !d->db.open(dbFile, requireExisting ?
            HubStore::OpenMode::Existing : HubStore::OpenMode::CreateOrImport) ||
        !d->db.purgeLogins(loginLifetimeMs)) return false;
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
