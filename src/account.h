#pragma once
#include "profiles.h"
#include "wallpaper.h"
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
    Q_PROPERTY(bool canResume READ canResume NOTIFY changed)
    Q_PROPERTY(QString server READ server NOTIFY changed)
    Q_PROPERTY(QString pin READ pin NOTIFY changed)
    Q_PROPERTY(QString user READ user NOTIFY changed)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QString id READ id NOTIFY changed)
    Q_PROPERTY(QString deviceNumber READ deviceNumber NOTIFY changed)
    Q_PROPERTY(bool assistanceEnabled READ assistanceEnabled NOTIFY assistanceChanged)
    Q_PROPERTY(bool assistanceSession READ assistanceSession NOTIFY assistanceChanged)
    Q_PROPERTY(QString verificationCode READ verificationCode NOTIFY assistanceChanged)
    Q_PROPERTY(int codeRemaining READ codeRemaining NOTIFY countdownChanged)
    Q_PROPERTY(bool coolingDown READ coolingDown NOTIFY assistanceChanged)
    Q_PROPERTY(QString defaultServer READ defaultServer CONSTANT)
    Q_PROPERTY(QString defaultPin READ defaultPin CONSTANT)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(int peerControllers READ peerControllers NOTIFY changed)
    Q_PROPERTY(Wallpapers *wallpapers READ wallpapers CONSTANT)
    Q_PROPERTY(bool deviceCards READ deviceCards NOTIFY changed)
    Q_PROPERTY(bool allowSameAccountControl READ allowSameAccountControl WRITE setAllowSameAccountControl NOTIFY changed)
    Q_PROPERTY(QVariantList trustedDevices READ trustedDevices NOTIFY changed)
public:
    Account(Session &session, const QString &profile);
    ~Account() override;
    bool online() const { return !m_id.isEmpty(); }
    bool busy() const { return m_socket && !online(); }
    bool canResume() const { return !online() && !savedTicket().isEmpty(); }
    QString server() const { return m_server; }
    QString pin() const { return m_pin; }
    QString user() const { return m_user; }
    QString name() const { return m_name; }
    QString id() const { return m_id; }
    QString deviceNumber() const { return m_number; }
    bool assistanceEnabled() const { return m_accepting; }
    bool assistanceSession() const { return m_assist; }
    QString updateRelay() const;
    QString verificationCode() const { return m_codeDeadline.hasExpired() ? QString() : m_code; }
    int codeRemaining() const { return int((m_codeDeadline.remainingTime() + 999) / 1000); }
    bool coolingDown() const { return m_cooling; }
    QString defaultServer() const;
    QString defaultPin() const;
    QString error() const { return m_error; }
    QVariantList devices() const;
    int peerControllers() const;
    QVariantList trustedDevices() const;
    Q_INVOKABLE void setDevicePinned(const QString &id, bool pinned);
    Wallpapers *wallpapers() { return &m_wallpapers; }
    bool deviceCards() const { return m_deviceCards; }
    bool allowSameAccountControl() const { return m_profiles.allowSameAccountControl(); }
    void setAllowSameAccountControl(bool enabled);
    Q_INVOKABLE void renameDevice(const QString &id, QString name);
    Q_INVOKABLE void login(QString server, QString pin, QString user, QString password, QString name, bool create,
                           bool rememberLogin = true);
    Q_INVOKABLE void autoLogin();
    void disconnectForRestart();
    Q_INVOKABLE void logout();
    Q_INVOKABLE void call(const QString &id);
    Q_INVOKABLE bool setServer(QString address, QString pin);
    Q_INVOKABLE void setAssistance(bool enabled);
    Q_INVOKABLE void refreshCode();
    Q_INVOKABLE void assist(QString number, QString code);
    Q_INVOKABLE void copyInvitation();
    Q_INVOKABLE void revoke(QString id);
    Q_INVOKABLE void remove(const QString &id);

signals:
    void changed();
    void loginRequired();
    void renameFinished(const QString &id, const QString &error);
    void assistanceChanged();
    void countdownChanged();
    void updatePrepared(const QJsonObject &login);
private:
    friend class Session;
    friend class PeerUpdate;
    friend class AccountTests;
    friend class Updater;
    enum class LoginMode { Password, Remember, Resume, Update };
    QString savedTicket() const;
    bool saveProfile(const QString &ticket);
    void requestLogout();
    void connectService(QJsonObject credentials);
    bool prepareUpdate(const QByteArray &room, const QByteArray &key);
    void resumeUpdate(const QJsonObject &data, const QString &source);
    void close(const QString &reason);
    void problem(const QString &reason);
    void resetCode();
    void syncAvailability();
    void send(QJsonObject message);
    void read();
    void handle(const QJsonObject &msg);
    void begin(const QJsonObject &msg);
    void end();
    bool canInteractLocally() const;
    bool reloadPeerAuthorization();
    void rejectLocked();
    bool active() const { return !m_peerId.isEmpty(); }
    bool trusted() const;
    bool canAutoGrant() const;
    bool grant();
    QString stage() const;

    Session &m_session;
    // Additional host streams borrow the authenticated directory connection.
    Account *m_directory = nullptr;
    bool m_multiHost = false;
    Profiles m_profiles;
    Wallpapers m_wallpapers;
    bool m_deviceCards = false;
    QSslSocket *m_socket = nullptr;
    QTimer m_pulse;
    QDeadlineTimer m_timeout;
    QJsonObject m_login;
    LoginMode m_loginMode = LoginMode::Password;
    bool m_supportsLogout = false;
    QString m_server, m_pin, m_name, m_user, m_id, m_error;
    QVariantList m_devices;
    CallRoute *m_route = nullptr;
    QString m_sid, m_peerId, m_peerName;
    quint16 m_updatePort = 0;
    bool m_updateLogin = false;
    QString m_updateRequest;
    QByteArray m_peerKey;
    bool m_host = false;
    bool m_autoGranted = false;
    QString m_number, m_code, m_offer, m_target;
    QDeadlineTimer m_codeDeadline;
    QTimer m_countdown;
    bool m_accepting = false, m_cooling = false, m_assist = false, m_manualBusy = false;
};
