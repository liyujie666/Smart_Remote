#include "profiles.h"
#include "relayprotocol.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QMessageAuthenticationCode>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUuid>
#include <openssl/evp.h>
#include <windows.h>
#include <dpapi.h>
#include <memory>

QByteArray protectUserData(QByteArray bytes, bool encrypt)
{
    DATA_BLOB input{DWORD(bytes.size()), reinterpret_cast<BYTE *>(bytes.data())}, output{};
    const auto ok = encrypt ?
        CryptProtectData(&input, L"Smart Remote", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output) :
        CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    if (!ok) return {};
    QByteArray result(reinterpret_cast<char *>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}

namespace {
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
Key keyFrom(const QByteArray &key, bool privateKey)
{
    const auto *bytes = reinterpret_cast<const unsigned char *>(key.constData());
    return Key(privateKey ? EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, bytes, key.size()) :
                            EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, bytes, key.size()), EVP_PKEY_free);
}
QByteArray mac(const QByteArray &key, const QByteArray &data)
{
    return QMessageAuthenticationCode::hash(data, key, QCryptographicHash::Sha256);
}
}

Profiles::Profiles(QString file) : path(file.isEmpty() ?
    QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/account.dat" : file)
{
    // Explicitly separate profiles can represent independent clients on one PC.
    if (!file.isEmpty()) profileNamespace = QFileInfo(file).absoluteFilePath().toCaseFolded();
    reload();
}

bool Profiles::reload()
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 2 * 1024 * 1024) return false;
    const auto obj = QJsonDocument::fromJson(protectUserData(file.readAll(), false)).object();
    if (QByteArray::fromHex(obj["seed"].toString().toLatin1()).size() != 32) return false;
    if (!data.isEmpty() && obj["seed"] != data["seed"]) return false;
    data = obj;
    return true;
}

bool Profiles::save(QJsonObject next)
{
    // Freeze the effective policy before a first grant/revocation creates
    // "grants". For legacy data the next normal write persists the safe default.
    if (next.contains("grants") && !next.contains("allowSameAccountControl"))
        next["allowSameAccountControl"] = allowSameAccountControl();
    QSaveFile file(path);
    const auto bytes = protectUserData(QJsonDocument(next).toJson(QJsonDocument::Compact), true);
    if (bytes.isEmpty() || bytes.size() > 2 * 1024 * 1024 || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit()) return false;
    data = next;
    return true;
}

bool Profiles::select(const QString &pin, const QString &user)
{
    scope = pin + "/" + user;
    return ensureProfile();
}

bool Profiles::ensureProfile()
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(100)) return false;
    if (!QFileInfo::exists(path) && data.isEmpty())
        return save({{"seed", QString::fromLatin1(relay::nonce().toHex())},
                     {"allowSameAccountControl", true}});
    return reload();
}

bool Profiles::allowSameAccountControl() const
{
    // Local to this installation, independent of the last login or hub.
    const auto value = data.value("allowSameAccountControl");
    // Through v0.10.1 revocation deleted the peer (and possibly its scope)
    // but always left "grants". Even a non-empty map may hide a deletion.
    // With no recorded preference, keep such installations on per-peer consent.
    return value.isUndefined() ? !data.contains("grants") : value.toBool();
}

bool Profiles::setAllowSameAccountControl(bool enabled)
{
    if (data.isEmpty() && !ensureProfile()) return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(100) || !reload()) return false;
    auto next = data;
    next["allowSameAccountControl"] = enabled;
    return save(next);
}

bool Profiles::requiresConfirmation(const QString &id) const
{
    return data["grants"].toObject()[scope].toObject()[id].toObject()["requireConfirmation"].toBool();
}

bool Profiles::remember(const QJsonObject &settings)
{
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(100) || !reload()) return false;
    auto next = data;
    next["settings"] = settings;
    return save(next);
}

bool Profiles::forgetLogin(const QString &ticket)
{
    if (ticket.isEmpty()) return true;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(100) || !reload()) return false;
    auto current = settings();
    // A delayed rejection from a second client must not erase a newer login.
    if (current["loginTicket"] != ticket) return true;
    current.remove("loginTicket");
    auto next = data;
    next["settings"] = current;
    return save(next);
}

bool Profiles::devicePinned(const QString &id) const
{
    return data["pinnedDevices"].toObject()[scope].toObject().contains(id);
}

bool Profiles::setDevicePinned(const QString &id, bool pinned)
{
    QLockFile lock(path + ".lock");
    if (scope.isEmpty() || id.size() != 64 || !lock.tryLock(100) || !reload()) return false;
    auto next = data, accounts = data["pinnedDevices"].toObject(), devices = accounts[scope].toObject();
    if (pinned) devices[id] = true;
    else devices.remove(id);
    if (devices.isEmpty()) accounts.remove(scope);
    else accounts[scope] = devices;
    next["pinnedDevices"] = accounts;
    return save(next);
}

QByteArray Profiles::derive(const QByteArray &purpose) const
{
    return mac(QByteArray::fromHex(data["seed"].toString().toLatin1()), purpose + scope.toUtf8());
}

QByteArray Profiles::token() const { return derive("SmartRemote/token/"); }

QByteArray Profiles::installationToken() const
{
    // Stable across account switches, distinct for each pinned hub. Never
    // send the DPAPI seed or reuse an account's desktop identity as this token.
    return mac(QByteArray::fromHex(data["seed"].toString().toLatin1()),
               "SmartRemote/installation/" + scope.section('/', 0, 0).toLatin1());
}

QString Profiles::deviceKey() const
{
    // A directory hint only. Never derive identity, grants or login credentials
    // from a Windows installation identifier. Only send the account-scoped hash.
    const auto guid = QUuid::fromString(QString::fromLatin1(QSysInfo::machineUniqueId()));
    if (scope.isEmpty() || guid.isNull()) return {};
    const auto input = "SmartRemote/device/windows/1/" + scope.toUtf8() + '/' +
                       profileNamespace.toUtf8() + '\0' + guid.toRfc4122();
    return QString::fromLatin1(QCryptographicHash::hash(input, QCryptographicHash::Sha256).toHex());
}

QByteArray Profiles::publicKey() const
{
    auto priv = keyFrom(derive("SmartRemote/x25519/"), true);
    unsigned char pub[32];
    size_t len = sizeof pub;
    if (!priv || EVP_PKEY_get_raw_public_key(priv.get(), pub, &len) != 1 || len != sizeof pub) return {};
    return QByteArray(reinterpret_cast<char *>(pub), len);
}

QString Profiles::id() const
{
    return QString::fromLatin1(QCryptographicHash::hash(token() + publicKey(), QCryptographicHash::Sha256).toHex());
}

QByteArray Profiles::sessionKey(const QByteArray &peerKey, const QByteArray &salt, const QString &sid,
                                const QString &peerId, bool host) const
{
    if (peerKey.size() != 32 || peerKey == publicKey() || salt.size() != 32 ||
        sid.size() != 64 || peerId.size() != 64) return {};
    auto local = keyFrom(derive("SmartRemote/x25519/"), true);
    auto remote = keyFrom(peerKey, false);
    if (!local || !remote) return {};
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
        EVP_PKEY_CTX_new(local.get(), nullptr), EVP_PKEY_CTX_free);
    unsigned char secret[32];
    size_t len = sizeof secret;
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), remote.get()) != 1 ||
        EVP_PKEY_derive(ctx.get(), secret, &len) != 1 || len != sizeof secret) return {};
    // HKDF-SHA256, one output block. Bind both roles and the fresh call id.
    auto prk = mac(salt, QByteArray::fromRawData(reinterpret_cast<char *>(secret), len));
    SecureZeroMemory(secret, sizeof secret);
    const auto roles = host ? id() + peerId : peerId + id();
    return mac(prk, "SmartRemote/desktop/1/" + sid.toLatin1() + roles.toLatin1() + char(1));
}

bool Profiles::trusted(const QString &id, const QByteArray &pub, bool elevated) const
{
    const auto entry = data["grants"].toObject()[scope].toObject()[id].toObject();
    const auto pinned = QByteArray::fromHex(entry["pub"].toString().toLatin1());
    return pinned.size() == 32 && (pub.isEmpty() || pub == pinned)
        && (!elevated || entry["administrator"].toBool());
}

QVariantList Profiles::grants(bool all) const
{
    QVariantList list;
    const auto scopes = data.value("grants").toObject();
    for (auto i = scopes.begin(); i != scopes.end(); ++i) {
        if (!all && i.key() != scope) continue;
        const auto peers = i.value().toObject();
        for (auto p = peers.begin(); p != peers.end(); ++p) {
            if (p.value().toObject()["requireConfirmation"].toBool()) continue;
            list.append(QVariantMap{{"id", p.key()}, {"user", i.key().section('/', 1)},
                                     {"administrator", p.value().toObject()["administrator"].toBool()},
                                     {"name", p.value().toObject()["name"].toString()}});
        }
    }
    return list;
}

bool Profiles::grant(const QString &id, const QString &name, const QByteArray &pub, bool elevated)
{
    QLockFile lock(path + ".lock");
    if (id.size() != 64 || pub.size() != 32 || !lock.tryLock(100) || !reload()) return false;
    auto next = data, scopes = data.value("grants").toObject(), peers = scopes[scope].toObject();
    peers[id] = QJsonObject{{"name", name}, {"pub", QString::fromLatin1(pub.toHex())},
                            {"administrator", elevated}};
    scopes[scope] = peers;
    next["grants"] = scopes;
    return save(next);
}

bool Profiles::revoke(const QString &id, bool all)
{
    QLockFile lock(path + ".lock");
    if (id.size() != 64 || (!all && scope.isEmpty()) || !lock.tryLock(100) || !reload()) return false;
    auto next = data, scopes = data.value("grants").toObject();
    for (const auto &key : all ? scopes.keys() : QStringList{scope}) {
        auto peers = scopes[key].toObject();
        if (all && !peers.contains(id)) continue;
        // Deleting the grant alone would silently restore the account default.
        // Only a fresh, explicit grant for this identity replaces this exception.
        peers[id] = QJsonObject{{"requireConfirmation", true}};
        scopes[key] = peers;
    }
    next["grants"] = scopes;
    return save(next);
}
