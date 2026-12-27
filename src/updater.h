#pragma once

#include <QFile>
#include <QJsonObject>
#include <QObject>
#include <QTemporaryDir>
#include <QUrl>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;
class Session;

namespace updates {
struct Asset {
    qint64 size = 0;
    QByteArray sha256;
};

struct Release {
    QString version, notes;
    QByteArray runtime;
    Asset setup, patch;
};

bool trustedUrl(const QUrl &url);
bool validVersion(const QString &version);
bool newer(const QString &candidate, const QString &current);
std::optional<Release> parseManifest(const QByteArray &signedData);
}

class Updater final : public QObject {
    Q_OBJECT
    Q_PROPERTY(Phase phase READ phase NOTIFY changed)
    Q_PROPERTY(QString version READ version NOTIFY changed)
    Q_PROPERTY(QString notes READ notes NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(bool patch READ patch NOTIFY changed)
    Q_PROPERTY(bool usingBackup READ usingBackup NOTIFY changed)
    Q_PROPERTY(bool installed READ installed CONSTANT)
    Q_PROPERTY(bool hasStandardLauncher READ hasStandardLauncher CONSTANT)
    Q_PROPERTY(qint64 size READ size NOTIFY changed)
    Q_PROPERTY(qint64 received READ received NOTIFY changed)
    Q_PROPERTY(bool automatic READ automatic WRITE setAutomatic NOTIFY automaticChanged)
    Q_PROPERTY(bool allowPeerUpdates READ allowPeerUpdates WRITE setAllowPeerUpdates NOTIFY automaticChanged)
public:
    enum Phase { Idle, Checking, Current, Available, Downloading, Ready, Failed };
    Q_ENUM(Phase)
    explicit Updater(Session &session, QNetworkAccessManager *network = nullptr);
    ~Updater() override;

    Phase phase() const { return m_phase; }
    QString version() const { return m_release.version; }
    QString notes() const { return m_release.notes; }
    QString error() const { return m_error; }
    bool patch() const { return m_patch; }
    bool usingBackup() const { return m_usingBackup; }
    bool installed() const { return !m_runtime.isEmpty(); }
    static constexpr int ReturnForUpdate = 70;
    static constexpr int ReturnForPeerUpdate = 71;
    static bool launchPrepared(qint64 sourcePid);
    bool commitRestart();
    void resumeAfterUpdate();
    void markRunning();
    bool hasStandardLauncher() const { return m_launcher; }
    void setHasStandardLauncher(bool enabled) { m_launcher = enabled; }
    Q_INVOKABLE void returnForUpdate();
    qint64 size() const { return asset().size; }
    qint64 received() const { return m_received; }
    bool automatic() const { return m_automatic; }
    bool allowPeerUpdates() const { return m_allowPeerUpdates; }
    void setAllowPeerUpdates(bool enabled);
    void setAutomatic(bool enabled);
    void startAutomaticChecks();
    Q_INVOKABLE void check();
    Q_INVOKABLE void download();
    Q_INVOKABLE void install();
    Q_INVOKABLE void cancel();

signals:
    void changed();
    void automaticChanged();

private:
    friend class UpdateTests;
    friend class PeerUpdateTests;
    friend class UiTests;
    friend class PeerUpdate;
    void checkPeerVersion(const QString &target);
    bool prepareRestart(const QJsonObject &resume);
    void abandonPeerUpdate();
    const updates::Asset &asset() const { return m_patch ? m_release.patch : m_release.setup; }
    void setPhase(Phase phase);
    void fail(const QString &message);
    void fetch();
    void readData();
    void finish();
    void resetTransfer();
    bool verifiedFile() const;
    bool canReplaceRuntime();

    Session &m_session;
    QNetworkAccessManager *m_network;
    QNetworkReply *m_reply = nullptr;
    updates::Release m_release;
    QByteArray m_manifest, m_runtime;
    QString m_error;
    Phase m_phase = Idle;
    bool m_automatic = true, m_patch = false;
    bool m_usingBackup = false;
    bool m_launcher = false;
    bool m_allowPeerUpdates = true;
    QString m_peerTarget;
    bool m_prepared = false;
    void *m_running = nullptr;
    qint64 m_received = 0;
    std::unique_ptr<QTemporaryDir> m_dir;
    QFile m_file;
};
