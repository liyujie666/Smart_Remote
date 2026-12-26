#pragma once
#include <QJsonObject>
#include <QVariantList>

// Windows user-bound storage for the account profile and short-lived update handoff.
QByteArray protectUserData(QByteArray bytes, bool encrypt);

// One DPAPI-protected installation seed. Identities and grants are scoped to
// the pinned server certificate and the canonical account name.
class Profiles {
public:
    explicit Profiles(QString path);
    QJsonObject settings() const { return data.value("settings").toObject(); }
    bool select(const QString &pin, const QString &user);
    bool remember(const QJsonObject &settings);
    bool forgetLogin(const QString &ticket);
    bool allowSameAccountControl() const;
    bool setAllowSameAccountControl(bool enabled);
    bool requiresConfirmation(const QString &id) const;
    bool devicePinned(const QString &id) const;
    bool setDevicePinned(const QString &id, bool pinned);
    QByteArray token() const;
    QByteArray installationToken() const;
    QString deviceKey() const;
    QByteArray publicKey() const;
    QString id() const;
    QByteArray sessionKey(const QByteArray &peerKey, const QByteArray &salt, const QString &sid,
                          const QString &peerId, bool host) const;
    bool trusted(const QString &id, const QByteArray &pub = {}, bool elevated = false) const;
    QVariantList grants(bool all) const;
    bool grant(const QString &id, const QString &name, const QByteArray &pub, bool elevated);
    bool revoke(const QString &id, bool all);
    bool reload();
private:
    bool ensureProfile();
    bool save(QJsonObject next);
    QByteArray derive(const QByteArray &purpose) const;
    QJsonObject data;
    QString path, scope, profileNamespace;
};
