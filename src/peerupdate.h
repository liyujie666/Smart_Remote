#pragma once

#include "protocol.h"
#include <QDeadlineTimer>
#include <QJsonObject>
#include <QObject>

class Session;
class Updater;

// A single update belongs to a single authorized control session. No retry
// across an ordinary disconnect, denial, local cancellation or screen lock.
class PeerUpdate final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString version READ version NOTIFY changed)
    Q_PROPERTY(QString localVersion READ localVersion CONSTANT)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY changed)
    Q_PROPERTY(bool offered READ offered NOTIFY changed)
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool reconnecting READ reconnecting NOTIFY changed)
    Q_PROPERTY(bool restoring READ restoring NOTIFY changed)
    Q_PROPERTY(bool rolledBack READ rolledBack NOTIFY changed)
    Q_PROPERTY(int secondsLeft READ secondsLeft NOTIFY changed)
public:
    explicit PeerUpdate(Session &session);
    void setUpdater(Updater *updater);
    QString version() const { return m_version; }
    QString localVersion() const { return m_localVersion; }
    QString detail() const;
    int progress() const { return m_progress; }
    bool offered() const;
    bool available() const;
    bool busy() const { return m_phase != None; }
    bool reconnecting() const { return m_phase == Reconnecting || m_phase == Verifying; }
    bool restoring() const { return m_restoring; }
    bool rolledBack() const { return m_rolledBack; }
    int secondsLeft() const;
    Q_INVOKABLE void request();
    Q_INVOKABLE void cancel();
    bool restore(const QJsonObject &data, qint64 expires);
    void installationFailed();
signals:
    void changed();
    void restartRequested();

private:
    friend class Session;
    friend class Account;
    friend class PeerUpdateTests;
    friend class UiTests;
    enum Phase { None, Checking, Downloading, Preparing, Restarting, Reconnecting, Verifying };
    enum Availability : quint8 { Supported, Portable, Disabled, Administrator, OldHub };
    enum Status : quint8 { CheckingRelease, GettingFile, PreparingInstall, UpdateFailed, HostBusy, Cancelled };
    Availability availability() const;
    void announce();
    void reset();
    bool receive(const wire::Message &message);
    void downloadChanged();
    void report(Status status, int percent = 0);
    void prepare();
    void sendRestart(const QJsonObject &login = {});
    bool recover();
    void retry();
    bool tick();
    void frameDecoded();
    void complete(const QString &message);
    bool usingHubRelay() const;

    Session &s;
    Updater *m_updater = nullptr;
    QString m_version, m_localVersion, m_address, m_relay, m_expectedPeer, m_retryDetail;
    QByteArray m_key, m_registration;
    quint16 m_port = 0;
    Phase m_phase = None;
    Availability m_availability = Supported;
    int m_progress = -1;
    QDeadlineTimer m_deadline, m_retryAt, m_progressAt;
    bool m_restoring = false, m_audio = false, m_acknowledged = false;
    bool m_resumed = false, m_rolledBack = false;
    int m_lastSecond = -1;
};
