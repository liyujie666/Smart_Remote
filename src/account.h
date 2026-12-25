#pragma once
#include "profiles.h"
#include <QDeadlineTimer>
#include <QObject>
#include <QTimer>

class Session;
class CallRoute;
class QSslSocket;

class Account final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool online READ online NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString server READ server NOTIFY changed)
    Q_PROPERTY(QString pin READ pin NOTIFY changed)
    Q_PROPERTY(QString user READ user NOTIFY changed)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QString id READ id NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(QVariantList trustedDevices READ trustedDevices NOTIFY changed)
public:
    Account(Session &session, const QString &profile);
    ~Account() override;
    bool online() const { return !m_id.isEmpty(); }
    bool busy() const { return m_socket && !online(); }
    QString server() const { return m_server; }
    QString pin() const { return m_pin; }
    QString user() const { return m_user; }
    QString name() const { return m_name; }
    QString id() const { return m_id; }
    QString error() const { return m_error; }
    QVariantList devices() const;
    QVariantList trustedDevices() const { return m_profiles.grants(!online()); }
    Q_INVOKABLE void login(QString server, QString pin, QString user, QString password, QString name, bool create);
    Q_INVOKABLE void logout();
    Q_INVOKABLE void call(const QString &id);
    Q_INVOKABLE void revoke(QString id);
    Q_INVOKABLE void remove(const QString &id);

signals:
    void changed();
private:
    friend class Session;
    void close(const QString &reason);
    void problem(const QString &reason);
    void send(QJsonObject message);
    void read();
    void handle(const QJsonObject &msg);
    void begin(const QJsonObject &msg);
    void end();
    bool active() const { return !m_peerId.isEmpty(); }
    bool trusted() const;
    bool grant();
    QString stage() const;

    Session &m_session;
    Profiles m_profiles;
    QSslSocket *m_socket = nullptr;
    QTimer m_pulse;
    QDeadlineTimer m_timeout;
    QJsonObject m_login;
    QString m_server, m_pin, m_name, m_user, m_id, m_error;
    QVariantList m_devices;
    CallRoute *m_route = nullptr;
    QString m_sid, m_peerId, m_peerName;
    QByteArray m_peerKey;
    bool m_host = false;
};
