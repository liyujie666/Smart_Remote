#pragma once

#include "lan.h"
#include "protocol.h"
#include "devices.h"
#include "account.h"
#include "filetransfer.h"
#include "streamcontrol.h"
#include <sr/viewer.h>
#include "peerupdate.h"
#include <QElapsedTimer>
#include <QQueue>
#include <QTcpServer>
#include <QTimer>
#include <functional>

class Listener final : public QTcpServer {
public:
    std::function<void(qintptr)> accept;
private:
    void incomingConnection(qintptr fd) override { accept(fd); }
};

// The same state machine runs at both ends. Only the host in Sharing can
// dispatch input. Only the viewer in Viewing can dispatch a frame.
class Session final : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(QStringList addresses READ addresses NOTIFY addressesChanged)
    Q_PROPERTY(QString address READ address NOTIFY stateChanged)
    Q_PROPERTY(QString peer READ peer NOTIFY stateChanged)
    Q_PROPERTY(QString code READ code NOTIFY stateChanged)
    Q_PROPERTY(bool controlAllowed READ controlAllowed NOTIFY stateChanged)
    Q_PROPERTY(int exitRemaining READ exitRemaining NOTIFY exitRemainingChanged)
    Q_PROPERTY(bool elevated READ elevated NOTIFY elevationChanged)
    Q_PROPERTY(bool adminOnStart READ adminOnStart WRITE setAdminOnStart NOTIFY adminPreferenceChanged)
    Q_PROPERTY(bool showStreamStats READ showStreamStats WRITE setShowStreamStats NOTIFY showStreamStatsChanged)
    Q_PROPERTY(int remaining READ remaining NOTIFY statsChanged)
    Q_PROPERTY(int seconds READ seconds NOTIFY statsChanged)
    Q_PROPERTY(int fps READ fps NOTIFY statsChanged)
    Q_PROPERTY(int latency READ latency NOTIFY statsChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    Q_PROPERTY(QString machine READ machine CONSTANT)
    Q_PROPERTY(int port READ port CONSTANT)
    Q_PROPERTY(bool viaRelay READ viaRelay NOTIFY routeChanged)
    Q_PROPERTY(Account* account READ account CONSTANT)
    Q_PROPERTY(bool accountSession READ accountSession NOTIFY stateChanged)
    Q_PROPERTY(QString routeLabel READ routeLabel NOTIFY routeChanged)
    Q_PROPERTY(bool trustedPeer READ trustedPeer NOTIFY stateChanged)
    Q_PROPERTY(bool autoGranted READ autoGranted NOTIFY stateChanged)
    Q_PROPERTY(bool audioAllowed READ audioAllowed NOTIFY audioChanged)
    Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY audioChanged)
    Q_PROPERTY(FileTransfer* transfer READ transfer CONSTANT)
    Q_PROPERTY(PeerUpdate* peerUpdate READ peerUpdate CONSTANT)
    Q_PROPERTY(Devices* devices READ devices CONSTANT)
    Q_PROPERTY(int targetHeight READ targetHeight NOTIFY profileChanged)
    Q_PROPERTY(int targetFps READ targetFps NOTIFY profileChanged)
    Q_PROPERTY(int targetMbps READ targetMbps NOTIFY profileChanged)
    Q_PROPERTY(bool adaptive READ adaptive NOTIFY profileChanged)
    Q_PROPERTY(int codecMode READ codecMode NOTIFY profileChanged)
    Q_PROPERTY(bool followDisplay MEMBER m_followDisplay NOTIFY displayPreferenceChanged)
    Q_PROPERTY(bool displayNegotiated READ displayNegotiated NOTIFY stateChanged)
    Q_PROPERTY(bool canSwitchDisplay READ canSwitchDisplay NOTIFY stateChanged)
    Q_PROPERTY(QSize desktopPixels READ desktopPixels NOTIFY desktopPixelsChanged)
    Q_PROPERTY(QString streamInfo READ streamInfo NOTIFY statsChanged)
    Q_PROPERTY(QString backend READ backend NOTIFY statsChanged)
    Q_PROPERTY(int throughput READ throughput NOTIFY statsChanged)
public:
    enum State { Idle, Listening, Authorizing, Sharing, Connecting, Waiting, Viewing, Registering };
    Q_ENUM(State)
    Session();
    Session(QList<lan::Endpoint> endpoints, quint16 port, const QString &profile = {});
    ~Session() override;

    State state() const { return m_state; }
    QStringList addresses() const;
    QString address() const { return viaRelay() ? m_relay : m_local.address.toString(); }
    QString peer() const { return m_peer; }
    QString code() const { return m_code; }
    bool controlAllowed() const { return m_state == Viewing ? m_viewer.control() : m_hostControl; }
    int exitRemaining() const { return m_exitRemaining; }
    Q_INVOKABLE bool requestExit();
    Q_INVOKABLE void cancelExit();
    Q_INVOKABLE bool confirmExit();
    bool elevated() const { return m_elevated; }
    static bool adminOnStart();
    void setAdminOnStart(bool enabled);
    bool showStreamStats() const { return m_showStreamStats; }
    void setShowStreamStats(bool enabled);
    void setElevated(bool elevated);
    Q_INVOKABLE void requestAdminRestart();
    int remaining() const;
    int seconds() const { return int((m_clock.elapsed() - m_since) / 1000); }
    int fps() const { return m_fps; }
    int latency() const { return m_viewer.latency(); }
    QString notice() const { return m_notice; }
    QString machine() const;
    int port() const { return m_port; }
    quint16 listeningPort() const { return m_server.serverPort(); }
    bool canSendFrame() const;
    Account *account() { return &m_account; }
    bool accountSession() const { return m_account.active(); }
    bool trustedPeer() const { return m_account.trusted(); }
    bool autoGranted() const { return m_account.m_autoGranted; }
    bool viaRelay() const { return !m_relay.isEmpty() || m_account.stage() == "relay"; }
    QString routeLabel() const;
    bool audioAllowed() const { return m_state == Viewing ? m_viewer.audio() : m_hostAudio; }
    bool muted() const { return m_muted; }
    void setMuted(bool muted);
    FileTransfer *transfer() { return &m_transfer; }
    PeerUpdate *peerUpdate() { return &m_peerUpdate; }
    Devices *devices() { return &m_devices; }
    codec::VideoSettings videoSettings() const;
    bool displayNegotiated() const { return m_displayNegotiated; }
    bool canSwitchDisplay() const { return m_desktopNegotiated && controlAllowed(); }
    QSize desktopPixels() const { return m_desktopPixels; }
    int targetHeight() const { return m_stream.target().height; }
    int targetFps() const { return m_stream.target().fps; }
    int targetMbps() const { return m_stream.target().bitrateKbps / 1000; }
    bool adaptive() const { return m_stream.adaptive(); }
    int codecMode() const { return m_stream.target().jpegOnly ? 2 : m_stream.target().hardware ? 0 : 1; }
    QString streamInfo() const;
    QString backend() const { return m_backend; }
    void setBackend(const QString &backend);
    int throughput() const { return m_throughput; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void host(const QString &ip);
    Q_INVOKABLE void join(const QString &ip, const QString &code);
    Q_INVOKABLE void hostRelay(const QString &address, const QString &adminHex);
    Q_INVOKABLE void joinRelay(const QString &address, const QString &code);
    Q_INVOKABLE void approve(bool control, bool audio = false, bool trust = false, bool trustAdmin = false);
    Q_INVOKABLE void revokePeer();
    Q_INVOKABLE void configureVideo(int height, int fps, int mbps, int mode, bool adaptive);
    Q_INVOKABLE void requestDisplay(QSize limit);
    Q_INVOKABLE void requestDesktopMode(QSize pixels);
    void reportDesktopMode(QSize requested, QSize actual, bool success);
    Q_INVOKABLE void stopAudio();
    Q_INVOKABLE void reject();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void copy(const QString &text);
    Q_INVOKABLE void clearNotice() { inform({}); }

    void sendFrame(const QByteArray &frame);
    void sendAudio(const QByteArray &packet);
    void frameDecoded();
    void sendInput(const wire::Input &input);
    Q_INVOKABLE void releaseInput();
    void inputBlocked();
    void finish(const QString &reason);
    Q_INVOKABLE void inform(const QString &text);

signals:
    void stateChanged();
    void exitRemainingChanged();
    void routeChanged();
    void addressesChanged();
    void statsChanged();
    void noticeChanged();
    void frameReceived(const QByteArray &frame);
    void frameAcknowledged();
    void audioReceived(const QByteArray &packet);
    void audioChanged();
    void profileChanged();
    void displayPreferenceChanged();
    void desktopModeRequested(QSize pixels);
    void desktopPixelsChanged();
    void elevationChanged();
    void adminPreferenceChanged();
    void showStreamStatsChanged();
    void adminRestartRequested();
    void inputReceived(const wire::Input &input);
    void filePanelInput(const wire::Input &input);
    void releaseRequested();

private:
    friend class Bridge;
    friend class Account;
    friend class PeerUpdate;
    void syncAvailability() { m_account.syncAvailability(); }
    void grant(bool control, bool audio);
    void deliverEncoded(const QByteArray &frame);
    void completeFrame(sr::session::Viewer::FrameId frame);
    void flushAudio();
    void transition(State next);
    void incoming(qintptr fd);
    void connectRelay(const QString &address, const QString &code, const QByteArray &key);
    void relayRead();
    qint64 queuedBytes() const;
    void attach(QSslSocket *socket);
    void encrypted();
    void lost();
    void dropSocket(bool graceful = false);
    bool send(wire::Type type, QByteArrayView payload = {});
    void receive();
    bool handle(const wire::Message &msg);
    void tick();

    QList<lan::Endpoint> m_endpoints;
    bool m_detectInterfaces = false;
    const quint16 m_port;
    Listener m_server;
    QSslSocket *m_socket = nullptr;
    QTimer m_tick;
    QElapsedTimer m_clock;
    qint64 m_since = 0, m_handshakeAt = 0, m_lastPeer = 0;
    qint64 m_sampleAt = 0, m_lastWarning = -5000, m_videoBytes = 0;
    qint64 m_nextFileChunk = 0;
    qint64 m_exitDeadline = 0;
    int m_exitRemaining = 0;
    int m_fps = 0, m_frames = 0, m_failures = 0;
    bool m_hostControl = false, m_hostAudio = false, m_muted = false;
    int m_throughput = 0;
    struct AudioPacket { QByteArray data; qint64 expires; };
    QQueue<AudioPacket> m_pendingAudio;
    QTimer m_audioRetry;
    StreamControl m_stream;
    sr::session::Viewer m_viewer;
    bool m_followDisplay = false, m_displayNegotiated = false;
    bool m_showStreamStats = true;
    bool m_elevated = false, m_adminPending = false, m_desktopNegotiated = false;
    QSize m_desktopRequest, m_desktopPixels;
    QTimer m_modeTimer;
    qint64 m_nextModeAt = 0;
    QSize m_displayLimit, m_pendingDisplay;
    QTimer m_displayTimer;
    FileTransfer m_transfer;
    Devices m_devices;
    Account m_account;
    PeerUpdate m_peerUpdate;
    bool m_locked = false;
    QString m_relay, m_backend;
    QByteArray m_room, m_adminKey;
    enum RoutePhase { Direct, Challenge, Reply, Paired } m_route = Direct;
    State m_state = Idle;
    lan::Endpoint m_local;
    QString m_peer, m_code, m_notice;
    QByteArray m_buffer;
};
