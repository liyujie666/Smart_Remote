#pragma once

#include "lan.h"
#include "controlchannel.h"
#include "videochannel.h"
#include "protocol.h"
#include "clipboardsync.h"
#include "devices.h"
#include "account.h"
#include "filetransfer.h"
#include "video.h"
#include <sr/host.h>
#include <sr/viewer_role.h>
#include "peerupdate.h"
#include <QElapsedTimer>
#include <QQueue>
#include <QSet>
#include <QTcpServer>
#include <QTimer>
#include <array>
#include <functional>

class Listener final : public QTcpServer {
public:
    std::function<void(qintptr)> accept;
private:
    void incomingConnection(qintptr fd) override { accept(fd); }
};

// Qt adapter for the two SDK roles. Session owns the socket, platform services
// and QML-facing state. Only a verified connection may enter either role.
class Session final : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(QVariantList controllers READ controllers NOTIFY controllersChanged)
    Q_PROPERTY(int controllerCount READ controllerCount NOTIFY controllersChanged)
    Q_PROPERTY(bool additionalSessions READ additionalSessions NOTIFY controllersChanged)
    Q_PROPERTY(bool pendingController READ pendingController NOTIFY controllersChanged)
    Q_PROPERTY(bool desktopLocked READ desktopLocked NOTIFY desktopChanged)
    Q_PROPERTY(bool remoteLocked READ remoteLocked NOTIFY remoteLockChanged)
    Q_PROPERTY(QStringList addresses READ addresses NOTIFY addressesChanged)
    Q_PROPERTY(QString address READ address NOTIFY stateChanged)
    Q_PROPERTY(QString peer READ peer NOTIFY stateChanged)
    Q_PROPERTY(QString code READ code NOTIFY stateChanged)
    Q_PROPERTY(bool controlAllowed READ controlAllowed NOTIFY stateChanged)
    Q_PROPERTY(int exitRemaining READ exitRemaining NOTIFY exitRemainingChanged)
    Q_PROPERTY(bool elevated READ elevated NOTIFY elevationChanged)
    Q_PROPERTY(bool adminOnStart READ adminOnStart WRITE setAdminOnStart NOTIFY adminPreferenceChanged)
    Q_PROPERTY(bool showStreamStats READ showStreamStats WRITE setShowStreamStats NOTIFY showStreamStatsChanged)
    Q_PROPERTY(bool clipboardEnabled READ clipboardEnabled WRITE setClipboardEnabled NOTIFY clipboardEnabledChanged)
    Q_PROPERTY(bool clipboardActive READ clipboardActive NOTIFY clipboardActiveChanged)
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
    Q_PROPERTY(bool canSwitchDisplay READ canSwitchDisplay NOTIFY displayCapabilityChanged)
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

    // The primary transport can end before the last secondary stream.
    State state() const { return m_state == Idle && !m_others.isEmpty() ? Sharing : m_state; }
    QVariantList controllers();
    int controllerCount() const;
    bool additionalSessions() const { return !m_others.isEmpty(); }
    bool pendingController() const;
    Q_INVOKABLE void disconnectController(const QString &id, bool revoke = false);
    Q_INVOKABLE void approveController(const QString &id);
    Q_INVOKABLE void setManagingControllers(bool managing);
    QStringList addresses() const;
    QString address() const { return viaRelay() ? m_relay : m_local.address.toString(); }
    QString peer() const { return m_peer; }
    QString code() const { return m_code; }
    bool controlAllowed() const { return m_state == Viewing ? m_viewer.control() :
        m_state == Sharing ? m_host.control() : m_state == Idle && controllerCount() > 0; }
    int exitRemaining() const { return m_exitRemaining; }
    Q_INVOKABLE bool requestExit();
    Q_INVOKABLE void cancelExit();
    Q_INVOKABLE bool confirmExit();
    bool desktopLocked() const { return m_locked; }
    bool remoteLocked() const { return m_state == Viewing && m_viewer.desktopLocked(); }
    bool elevated() const { return m_elevated; }
    static bool adminOnStart();
    void setAdminOnStart(bool enabled);
    Q_INVOKABLE bool startWithWindows() const;
    Q_INVOKABLE QString setStartWithWindows(bool enabled);
    bool showStreamStats() const { return m_showStreamStats; }
    void setShowStreamStats(bool enabled);
    bool clipboardEnabled() const { return m_clipboardEnabled; }
    bool clipboardActive() const;
    void setClipboardEnabled(bool enabled);
    Q_INVOKABLE void setClipboardPaused(bool paused);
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
    bool audioAllowed() const { return m_state == Viewing ? m_viewer.audio() : m_state == Sharing && m_host.audio(); }
    bool muted() const { return m_muted; }
    void setMuted(bool muted);
    FileTransfer *transfer() { return &m_transfer; }
    PeerUpdate *peerUpdate() { return &m_peerUpdate; }
    Devices *devices() { return &m_devices; }
    codec::VideoSettings videoSettings() const;
    bool displayNegotiated() const {
        return m_state == Viewing ? m_viewer.displayNegotiated() : m_state == Sharing && m_host.displayNegotiated();
    }
    bool canSwitchDisplay() const {
        return m_state == Viewing ? m_viewer.canSwitchDisplay() : m_state == Sharing && m_host.canSwitchDisplay();
    }
    QSize desktopPixels() const { return m_desktopPixels; }
    int targetHeight() const { return m_host.stream().target().height; }
    int targetFps() const { return m_host.stream().target().fps; }
    int targetMbps() const { return m_host.stream().target().bitrateKbps / 1000; }
    bool adaptive() const { return m_host.stream().adaptive(); }
    int codecMode() const { return m_codecMode; }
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
    void controllersChanged();
    void controllerAdded(Session *stream);
    void controllerAttention();
    void stateChanged();
    void desktopChanged();
    void remoteLockChanged();
    void displayCapabilityChanged();
    void exitRemainingChanged();
    void routeChanged();
    void addressesChanged();
    void statsChanged();
    void noticeChanged();
    void frameReceived(const QByteArray &frame, bool hevc);
    void frameAcknowledged(bool rejectedHevc);
    void audioReceived(const QByteArray &packet);
    void audioChanged();
    void profileChanged();
    void displayPreferenceChanged();
    void desktopModeRequested(QSize pixels);
    void desktopPixelsChanged();
    void elevationChanged();
    void adminPreferenceChanged();
    void showStreamStatsChanged();
    void clipboardEnabledChanged();
    void clipboardActiveChanged();
    void adminRestartRequested();
    void inputReceived(const wire::Input &input);
    void textReceived(const QString &text);
    void filePanelInput(const wire::Input &input);
    void controllerPanelInput(const wire::Input &input);
    void dismissControllerPanel();
    void releaseRequested();

private:
    friend class Bridge;
    friend class AccountTests;
    void desktopState(bool locked, bool disconnected);
    bool notifyDesktopLock();
    friend class Account;
    friend class PeerUpdate;
    Session *group() { return m_primary ? m_primary : this; }
    bool addController(const QJsonObject &msg);
    void refreshControllers();
    bool acceptInput(const wire::Input *input);
    void releaseOwner();
    void freezeControllers();
    QList<Session *> participants();
    Session *m_primary = nullptr;
    QList<Session *> m_others;
    Session *m_owner = nullptr;
    QDeadlineTimer m_turn;
    QSet<int> m_held, m_suppressed;
    bool m_managing = false;
    QString m_controllerId;
    quint64 m_nextController = 0;
    void syncAvailability() { m_account.syncAvailability(); }
    void hostConnected(bool autoApprove, bool audio = false);
    void grant(bool control, bool audio);
    void deliverEncoded(const QByteArray &frame, bool refinement = false);
    bool offerHevc(bool host) const;
    void completeFrame(sr::viewer::Viewer::FrameId frame, bool decoded = true);
    void flushAudio();
    bool clipboardNegotiated() const;
    void updateClipboard();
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
    Punch *controlTransport() const;
    bool renewControl();
    void sendControl(wire::Type type, QByteArrayView payload = {});
    void receive();
    bool handle(const wire::Message &msg);
    bool handleHost(const wire::Message &msg, qint64 now);
    bool handleViewer(const wire::Message &msg, qint64 now);
    void tick();
    void resetVideoContent() { m_textDesktop = m_keepTextSize = false; }

    QList<lan::Endpoint> m_endpoints;
    bool m_detectInterfaces = false;
    const quint16 m_port;
    Listener m_server;
    QSslSocket *m_socket = nullptr;
    ControlChannel m_control;
    VideoChannel m_video;
    QQueue<sr::viewer::Viewer::FrameId> m_retireAfter;
    QTimer m_tick;
    QElapsedTimer m_clock;
    qint64 m_since = 0, m_handshakeAt = 0;
    qint64 m_sampleAt = 0, m_videoBytes = 0;
    // Track the rejected chain across FIFO ACKs, including any AVC IDR
    // already in flight when the fallback request arrives.
    quint64 m_sentFrame = 0, m_lastHevcFrame = 0;
    std::array<qint64, sr::session::StreamControl::MaxFrames> m_traceSentUs{};
    QElapsedTimer m_traceReceived;
    qint64 m_nextFileChunk = 0;
    qint64 m_exitDeadline = 0;
    int m_exitRemaining = 0;
    int m_fps = 0, m_frames = 0, m_failures = 0;
    bool m_muted = false;
    int m_throughput = 0;
    struct AudioPacket { QByteArray data; qint64 expires; };
    QQueue<AudioPacket> m_pendingAudio;
    QTimer m_audioRetry;
    sr::host::Host m_host;
    int m_codecMode = 0; // Automatic, software AVC, JPEG, hardware AVC.
    bool m_hevcFailed = false;
    bool m_textDesktop = false, m_keepTextSize = false;
    sr::viewer::Viewer m_viewer;
    bool m_followDisplay = false;
    bool m_showStreamStats = true;
    bool m_clipboardEnabled = true, m_clipboardPaused = false;
    ClipboardSync m_clipboard;
    bool m_elevated = false, m_adminPending = false;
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
    bool m_disconnectedSession = false;
    QString m_relay, m_backend;
    QByteArray m_room, m_adminKey;
    enum RoutePhase { Direct, Challenge, Reply, Paired } m_route = Direct;
    State m_state = Idle;
    lan::Endpoint m_local;
    QString m_peer, m_code, m_notice;
    QByteArray m_buffer;
};
