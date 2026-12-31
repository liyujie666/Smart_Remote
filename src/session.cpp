#include "session.h"
#include "audio.h"
#include "callroute.h"
#include "relayprotocol.h"
#include <QCoreApplication>
#include <QDir>
#include <QLoggingCategory>
#include <QNetworkProxy>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QtEndian>
#include <algorithm>
#include <utility>

using wire::Type;
using sr::viewer::Viewer;
using sr::host::Host;
namespace {
Q_LOGGING_CATEGORY(sessionVideo, "smartremote.video", QtInfoMsg)

QSize pixels(sr::wire::DisplaySize size)
{
    return size.width ? QSize(size.width, size.height) : QSize{};
}

sr::wire::DisplaySize dimensions(QSize size)
{
    return size == QSize{} ? sr::wire::DisplaySize{} : sr::wire::DisplaySize{size.width(), size.height()};
}

QByteArrayView viewBytes(sr::wire::Bytes bytes)
{
    return {reinterpret_cast<const char *>(bytes.data()), qsizetype(bytes.size())};
}

constexpr int InviteSeconds = 300;
constexpr int ConsentSeconds = Viewer::ConsentSeconds;
constexpr int ExitSeconds = 15;
constexpr int MaxAttempts = 5;
QString preferencesPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/preferences.ini";
}

// The Run value itself is the preference. Never create it on startup or
// restore it from a stale preferences.ini after the user has removed it.
QSettings startupSettings()
{
    if (QStandardPaths::isTestModeEnabled())
        return QSettings(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                         + "/startup-test.ini", QSettings::IniFormat);
    return QSettings(R"(HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run)",
                     QSettings::Registry64Format);
}

QString startupCommand()
{
    // Logon must not prompt for elevation, even if manual launches do.
    return QStringLiteral("\"%1\" --standard").arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()));
}
}

Session::Session() : Session(lan::interfaces(), wire::Port)
{
    m_detectInterfaces = true;
    m_account.wallpapers()->configure(Wallpapers::primaryWallpaper, preferencesPath());
}

Session::Session(QList<lan::Endpoint> endpoints, quint16 port, const QString &profile)
    : m_endpoints(std::move(endpoints)), m_port(port), m_account(*this, profile), m_peerUpdate(*this)
{
    m_showStreamStats = QSettings(preferencesPath(), QSettings::IniFormat).value("showStreamStats", true).toBool();
    m_clipboardEnabled = QSettings(preferencesPath(), QSettings::IniFormat).value("clipboardEnabled", true).toBool();
    m_clipboard.setTransport([this](Type type, QByteArrayView payload) {
        return clipboardNegotiated() && send(type, payload);
    }, [this] {
        return m_socket && m_pendingAudio.isEmpty() && queuedBytes() < 65536
            && (m_state != Sharing || !m_host.stream().feedbackLate(m_clock.elapsed()));
    });
    connect(&m_clipboard, &ClipboardSync::activeChanged, this, &Session::clipboardActiveChanged);
    connect(&m_clipboard, &ClipboardSync::warning, this, &Session::inform);
    connect(this, &Session::controllerAdded, this, [this](Session *stream) {
        connect(stream, &Session::clipboardActiveChanged, this, &Session::clipboardActiveChanged);
        // Suspend the current clipboard before even starting the new
        // route. refreshControllers() resumes the sole remaining member.
        for (auto *member : participants()) member->setClipboardPaused(true);
    });
    connect(this, &Session::stateChanged, this, &Session::updateClipboard);
    connect(this, &Session::desktopChanged, this, &Session::updateClipboard);
    connect(this, &Session::remoteLockChanged, this, &Session::updateClipboard);
    connect(&m_peerUpdate, &PeerUpdate::changed, this, &Session::updateClipboard);
    connect(&m_transfer, &FileTransfer::inputBlockedChanged, this, &Session::updateClipboard);
    m_clock.start();
    connect(this, &Session::releaseRequested, this, &Session::releaseOwner);
    m_audioRetry.setSingleShot(true);
    m_audioRetry.setTimerType(Qt::PreciseTimer);
    connect(&m_audioRetry, &QTimer::timeout, this, &Session::flushAudio);
    connect(&m_video, &VideoChannel::reliable, this, [this](Type type, const QByteArray &data) {
        if (m_state == Viewing || m_state == Sharing) send(type, data);
    });
    connect(&m_video, &VideoChannel::acknowledged, this, [this] {
        if (m_state == Sharing && !handleHost({Type::FrameAck, {}}, m_clock.elapsed()))
            finish(tr("收到无效的视频确认，已断开。"));
    });
    connect(&m_video, &VideoChannel::frameReady, this, [this](const QByteArray &frame) {
        if (m_state != Viewing || !handleViewer({Type::Frame, frame}, m_clock.elapsed()))
            finish(tr("收到无效的视频帧，已断开。"));
    });
    connect(&m_control, &ControlChannel::received, this, [this](const wire::Message &msg) {
        // Never dispatch directly to native input. Retain the same permission,
        // lock, update and file-dialog checks as a legacy TLS input.
        if (m_state == Sharing && m_host.control() && !handleHost(msg, m_clock.elapsed()))
            finish(tr("对方发送了无效的操作，已断开。"));
    });
    connect(&m_control, &ControlChannel::fallback, this, [this](const QByteArray &packet) {
        if (controlAllowed()) send(Type::ControlFallback, packet);
    });
    connect(&m_control, &ControlChannel::expired, this, [this] {
        if (m_state != Sharing) return;
        emit releaseRequested();
        if (m_state == Sharing) renewControl();
    });
    connect(this, &Session::stateChanged, this, &Session::routeChanged);
    m_transfer.setTransport([this](const QByteArray &data) {
        return (m_state == Sharing || m_state == Viewing) && send(Type::File, data);
    }, [this] {
        const auto now = m_clock.elapsed();
        if (!m_socket || !m_pendingAudio.isEmpty() || queuedBytes() >= 65536 || now < m_nextFileChunk
            || (m_state == Sharing && m_host.stream().feedbackLate(now)))
            return false;
        // Leave room for the interactive stream on a congested connection.
        const int delay = m_state == Sharing ? m_host.stream().delay() : latency();
        const auto level = std::max(m_state == Sharing ? m_host.stream().level() : 0,
                                    delay > 180 ? 4 : delay > 90 ? 2 : 0);
        m_nextFileChunk = now + (level ? 8LL << level : 0);
        return true;
    });
    connect(&m_transfer, &FileTransfer::inputBlockedChanged, this, [this] {
        if (m_state == Sharing) {
            if (m_transfer.inputBlocked() || m_control.active()) emit releaseRequested();
            if (m_control.active()) renewControl();
        } else if (m_transfer.inputBlocked()) releaseInput();
    });
    connect(&m_transfer, &FileTransfer::pickerOpened, this, [this] {
        if (m_state == Sharing) emit releaseRequested();
    });
    m_server.setProxy(QNetworkProxy::NoProxy);
    m_server.accept = [this](qintptr fd) { incoming(fd); };
    m_tick.setInterval(250);
    connect(&m_tick, &QTimer::timeout, this, &Session::tick);
    // Coalesce rapid changes without resetting in-flight frame accounting.
    m_displayTimer.setSingleShot(true);
    m_displayTimer.setInterval(150);
    connect(&m_displayTimer, &QTimer::timeout, this, [this] {
        if (m_state == Sharing) m_displayLimit = m_pendingDisplay;
    });
    m_modeTimer.setSingleShot(true);
    connect(&m_modeTimer, &QTimer::timeout, this, [this] {
        if (m_state != Sharing || !canSwitchDisplay()) return;
        m_nextModeAt = m_clock.elapsed() + 1200;
        emit desktopModeRequested(m_desktopRequest);
    });
}

bool Session::adminOnStart()
{
    return QSettings(preferencesPath(), QSettings::IniFormat).value("adminOnStart", true).toBool();
}

void Session::setAdminOnStart(bool enabled)
{
    if (state() != Idle || m_adminPending) return;
    QSettings settings(preferencesPath(), QSettings::IniFormat);
    settings.setValue("adminOnStart", enabled);
    settings.sync();
    if (settings.status() != QSettings::NoError) inform(tr("启动偏好保存失败。"));
    emit adminPreferenceChanged();
}

bool Session::startWithWindows() const
{
    return startupSettings().value("SmartRemote").toString().compare(startupCommand(), Qt::CaseInsensitive) == 0;
}

QString Session::setStartWithWindows(bool enabled)
{
    if (state() != Idle || m_adminPending) return tr("请在空闲时修改开机自动启动设置。");
    auto settings = startupSettings();
    const auto command = startupCommand();
    const auto current = settings.value("SmartRemote");
    if (current.isValid() && current.toString().compare(command, Qt::CaseInsensitive) != 0)
        return tr("已有其他程序或副本使用 SmartRemote 启动项，请先检查 Windows 启动设置。");
    if (enabled && command.size() > 260)
        return tr("程序路径过长，请将客户端放到较短的路径后重试。");
    if (enabled) settings.setValue("SmartRemote", command);
    else if (current.isValid()) settings.remove("SmartRemote");
    settings.sync();
    if (settings.status() != QSettings::NoError || startWithWindows() != enabled)
        return tr("无法保存开机自动启动设置，请检查当前用户的写入权限。");
    return {};
}

void Session::setShowStreamStats(bool enabled)
{
    if (m_showStreamStats == enabled) return;
    m_showStreamStats = enabled;
    QSettings settings(preferencesPath(), QSettings::IniFormat);
    settings.setValue("showStreamStats", enabled);
    settings.sync();
    if (settings.status() != QSettings::NoError) inform(tr("偏好保存失败，显示设置仅本次生效。"));
    emit showStreamStatsChanged();
}

bool Session::clipboardActive() const
{
    if (m_clipboard.active()) return true;
    return std::any_of(m_others.cbegin(), m_others.cend(),
        [](const Session *s) { return s->m_clipboard.active(); });
}

bool Session::clipboardNegotiated() const
{
    return (m_state == Sharing || m_state == Viewing) && controlAllowed() && m_socket
        && lan::supportsClipboard(*m_socket);
}

void Session::updateClipboard()
{
    m_clipboard.configure(clipboardNegotiated(), m_clipboardEnabled && !m_clipboardPaused
        && !m_locked && !remoteLocked() && !m_peerUpdate.busy() && !m_transfer.inputBlocked());
}

void Session::setClipboardPaused(bool paused)
{
    m_clipboardPaused = paused;
    updateClipboard();
}

void Session::setClipboardEnabled(bool enabled)
{
    if (m_clipboardEnabled == enabled) return;
    m_clipboardEnabled = enabled;
    updateClipboard();
    QSettings settings(preferencesPath(), QSettings::IniFormat);
    settings.setValue("clipboardEnabled", enabled);
    settings.sync();
    if (settings.status() != QSettings::NoError) inform(tr("偏好保存失败，剪贴板设置仅本次生效。"));
    emit clipboardEnabledChanged();
}

void Session::setElevated(bool elevated)
{
    if (state() != Idle || m_elevated == elevated) return;
    m_elevated = elevated;
    emit elevationChanged();
}

void Session::requestAdminRestart()
{
    if (state() != Idle || m_elevated || m_account.busy() || m_adminPending) return;
    QScopedValueRollback<bool> guard(m_adminPending, true);
    emit adminRestartRequested();
}

Session::~Session()
{
    m_server.close();
    dropSocket();
}

QStringList Session::addresses() const
{
    QStringList list;
    for (const auto &ep : m_endpoints)
        list << ep.address.toString();
    list.removeDuplicates();
    return list;
}

QString Session::machine() const { return QSysInfo::machineHostName(); }

QString Session::routeLabel() const
{
    if (accountSession() && m_account.stage().isEmpty()) return tr("请求连接");
    if (viaRelay()) return tr("服务器中继");
    if (m_account.stage() == "p2p") return tr("P2P 打洞直连");
    return tr("局域网直连");
}

void Session::revokePeer()
{
    if (autoGranted() || trustedPeer()) m_account.revoke(m_account.m_peerId);
}

void Session::refresh()
{
    if (state() != Idle) return;
    m_endpoints = lan::interfaces();
    emit addressesChanged();
    inform(m_endpoints.isEmpty() ? tr("没有找到局域网 IPv4 地址，请检查网络。") : tr("已刷新本机地址"));
}

int Session::remaining() const
{
    return std::max(0, (m_state == Listening ? InviteSeconds : ConsentSeconds) - seconds());
}

void Session::inform(const QString &text)
{
    m_notice = text;
    emit noticeChanged();
}

void Session::copy(const QString &text)
{
    if (text.isEmpty()) return;
    ClipboardSync::copyPrivate(text);
    inform(tr("已复制到剪贴板"));
}

void Session::transition(State next)
{
    const auto now = m_clock.elapsed();
    if (next == Connecting && !m_account.m_host) {
        m_viewer.begin(now, accountSession());
    } else if (next == Waiting) {
        if (!m_socket || !m_viewer.connected(now, {lan::supportsDisplayLimit(*m_socket),
                lan::supportsDesktopMode(*m_socket), lan::supportsPeerUpdate(*m_socket),
                m_peerUpdate.reconnecting(), lan::supportsText(*m_socket), lan::supportsDesktopLock(*m_socket),
                lan::supportsHevc(*m_socket)}))
            return finish(tr("连接状态异常，已断开。"));
    } else if (next != Viewing) {
        m_viewer.stop();
    }
    m_state = next;
    if (next == Idle) m_peerUpdate.reset();
    cancelExit();
    m_since = now;
    m_sampleAt = m_since;
    m_frames = m_fps = 0;
    m_videoBytes = m_throughput = 0;
    m_sentFrame = m_lastHevcFrame = 0;
    m_hevcFailed = false;
    resetVideoContent();
    m_traceSentUs.fill(-1);
    m_traceReceived.invalidate();
    m_audioRetry.stop();
    m_pendingAudio.clear();
    m_nextFileChunk = 0;
    m_displayTimer.stop();
    m_displayLimit = m_pendingDisplay = {};
    m_modeTimer.stop();
    m_nextModeAt = 0;
    m_desktopRequest = m_desktopPixels = {};
    m_backend.clear();
    m_transfer.setActive(next == Sharing || next == Viewing);
    if (state() == Idle) m_tick.stop();
    else m_tick.start();
    if (!m_primary && (next == Sharing || next == Idle)) refreshControllers();
    emit stateChanged();
    emit displayCapabilityChanged();
    if (next == Idle) emit remoteLockChanged();
    emit desktopPixelsChanged();
    emit audioChanged();
    emit statsChanged();
}

void Session::hostRelay(const QString &address, const QString &adminHex)
{
    if (m_locked || state() != Idle) return;
    const auto hex = adminHex.trimmed().toLower().toLatin1();
    const auto key = QByteArray::fromHex(hex);
    if (key.size() != 32 || key.toHex() != hex) {
        inform(tr("请输入中继管理员提供的 64 位十六进制接入密钥。"));
        return;
    }
    connectRelay(address, lan::newCode(), key);
}

void Session::joinRelay(const QString &address, const QString &code)
{
    if (!m_locked && state() == Idle) connectRelay(address, code, {});
}

void Session::connectRelay(const QString &address, const QString &code, const QByteArray &key)
{
    const auto endpoint = relay::parse(address);
    const auto secret = lan::normalizeCode(code);
    if (!endpoint) {
        inform(tr("请输入中继域名或 IPv4 地址，可附加端口。"));
        return;
    }
    if (secret.isEmpty()) {
        inform(tr("请检查 24 位一次性连接码。"));
        return;
    }
    auto *socket = new QSslSocket(this);
    const bool host = !key.isEmpty();
    if (!lan::initTls() || !lan::configure(socket, secret, host, false, true, offerHevc(host))) {
        socket->deleteLater();
        inform(tr("加密组件初始化失败。"));
        return;
    }
    m_relay = endpoint->display();
    if (host) m_code = m_peerUpdate.restoring() ? QString{} : code;
    else if (!m_peerUpdate.reconnecting()) m_peer = m_relay;
    m_route = Challenge;
    m_adminKey = key;
    if (host) m_peerUpdate.m_registration = key;
    m_room = relay::room(secret);
    clearNotice();
    attach(socket);
    transition(host ? Registering : Connecting);
    socket->connectToHost(endpoint->host, endpoint->port, QIODevice::ReadWrite, QAbstractSocket::IPv4Protocol);
}

void Session::relayRead()
{
    auto *s = m_socket;
    if (m_route == Challenge) {
        if (s->bytesAvailable() < relay::NonceBytes) return;
        const auto req = relay::request(s->read(relay::NonceBytes), m_room, m_adminKey);
        m_adminKey.clear();
        m_room.clear();
        m_route = Reply;
        if (s->write(req) != req.size()) return lost();
    }
    while (m_socket == s && m_route == Reply && s->bytesAvailable()) {
        const auto status = s->read(1);
        if (status == "W" && m_state == Registering) {
            transition(Listening);
            continue;
        }
        if (status == "W" && m_state == Listening) continue;
        if (status != "S" || s->bytesAvailable() || (m_state != Listening && m_state != Connecting))
            return lost();
        m_route = Paired;
        m_handshakeAt = m_clock.elapsed();
        if (m_state == Listening) {
            if (s->write("R", 1) != 1) return lost();
            s->flush();
            if (m_socket == s) s->startServerEncryption();
        } else {
            m_viewer.begin(m_handshakeAt, false);
            s->startClientEncryption();
        }
    }
}

void Session::host(const QString &ip)
{
    if (m_locked || state() != Idle) return;
    auto ep = std::find_if(m_endpoints.cbegin(), m_endpoints.cend(),
        [&](const auto &e) { return e.address.toString() == ip; });
    if (ep == m_endpoints.cend()) {
        inform(tr("请先连接局域网并选择本机地址。"));
        return;
    }
    if (!lan::initTls()) {
        inform(tr("找不到可用的 OpenSSL 加密组件，请检查程序目录。"));
        return;
    }
    if (!m_server.listen(ep->address, m_port)) {
        inform(tr("无法在所选地址监听，请刷新地址或检查端口 %1 是否被占用。").arg(m_port));
        return;
    }
    m_local = *ep;
    m_failures = 0;
    m_code = lan::newCode();
    clearNotice();
    transition(Listening);
}

void Session::join(const QString &ip, const QString &code)
{
    if (m_locked || state() != Idle) return;
    const QHostAddress address(ip.trimmed());
    auto ep = std::find_if(m_endpoints.cbegin(), m_endpoints.cend(),
        [&](const auto &e) { return e.accepts(address); });
    if (address.toString() != ip.trimmed() || ep == m_endpoints.cend()
        || (!address.isLoopback() && addresses().contains(address.toString()))) {
        inform(tr("请输入同一局域网内另一台电脑的 IPv4 地址。"));
        return;
    }
    const auto key = lan::normalizeCode(code);
    if (key.isEmpty()) {
        inform(tr("连接码应包含 24 位字母或数字，可保留分隔符。"));
        return;
    }
    if (!lan::initTls()) {
        inform(tr("找不到可用的 OpenSSL 加密组件，请检查程序目录。"));
        return;
    }
    auto *socket = new QSslSocket(this);
    if (!lan::configure(socket, key, false, false, true, offerHevc(false))) {
        socket->deleteLater();
        inform(tr("加密组件初始化失败。"));
        return;
    }
    m_local = *ep;
    m_peer = address.toString();
    clearNotice();
    attach(socket);
    transition(Connecting);
    socket->connectToHostEncrypted(m_peer, m_port);
}

void Session::incoming(qintptr fd)
{
    auto *socket = new QSslSocket(this);
    if (!socket->setSocketDescriptor(fd) || m_state != Listening || m_socket
        || (m_peerUpdate.restoring() ? socket->peerAddress().toString() != m_peerUpdate.m_expectedPeer
                                     : !m_local.accepts(socket->peerAddress()))
        || !lan::configure(socket, m_peerUpdate.restoring() ? m_peerUpdate.m_key : lan::normalizeCode(m_code),
                           true, false, true, offerHevc(true))) {
        socket->abort();
        socket->deleteLater();
        return;
    }
    attach(socket);
    socket->startServerEncryption();
}

void Session::attach(QSslSocket *socket)
{
    m_socket = socket;
    m_handshakeAt = m_clock.elapsed();
    connect(socket, &QSslSocket::encrypted, this, &Session::encrypted);
    connect(socket, &QSslSocket::readyRead, this, &Session::receive);
    connect(socket, &QSslSocket::disconnected, this, &Session::lost);
    connect(socket, &QSslSocket::errorOccurred, this, &Session::lost);
}

void Session::encrypted()
{
    if (!m_socket || !lan::verified(*m_socket)) {
        lost();
        return;
    }
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    if ((m_peerUpdate.restoring() || m_peerUpdate.reconnecting()) &&
        (!lan::supportsPeerUpdate(*m_socket) || m_locked || m_peerUpdate.m_deadline.hasExpired()))
        return finish(tr("更新重连已失效，请重新连接。"));
    if (m_state == Listening && remaining() > 0) {
        m_server.close();
        m_peer = viaRelay() ? m_relay : m_socket->peerAddress().toString();
        m_code.clear();
        clearNotice();
        if (m_peerUpdate.restoring()) {
            m_peerUpdate.m_restoring = false;
            m_peerUpdate.m_key.clear();
            m_peerUpdate.m_registration.clear();
            hostConnected(true, m_peerUpdate.m_audio);
            emit m_peerUpdate.changed();
            inform(tr("已恢复更新前的控制连接，本次以普通权限运行。"));
        } else hostConnected(false);
    } else if (m_state == Connecting) {
        transition(Waiting);
    } else {
        finish(tr("邀请已失效，请重新连接。"));
    }
}

void Session::hostConnected(bool autoApprove, bool audio)
{
    // Manual TLS, a committed account route and a verified update resume all
    // enter the same host role. Trust is decided by the local adapter only.
    if (!m_socket || !lan::verified(*m_socket) || (m_state != Listening &&
            !(m_state == Connecting && accountSession() && m_account.m_host)))
        return finish(tr("连接状态异常，已断开。"));
    m_host.begin(m_clock.elapsed(), {lan::supportsDisplayLimit(*m_socket),
        lan::supportsDesktopMode(*m_socket), lan::supportsPeerUpdate(*m_socket),
        lan::supportsText(*m_socket), lan::supportsHevc(*m_socket)});
    if (autoApprove) grant(true, audio);
    else transition(Authorizing);
}

void Session::approve(bool control, bool audio, bool trust, bool trustAdmin)
{
    if (m_state != Authorizing || m_locked) return;
    if (!remaining()) { reject(); return; }
    if ((trust || trustAdmin) && (trust == trustAdmin || trustAdmin != m_elevated ||
        !control || !accountSession() || !m_account.grant())) {
        inform(tr("无法保存免确认授权，请取消勾选后重试。"));
        return;
    }
    grant(control, audio);
}

void Session::grant(bool control, bool audio)
{
    const sr::wire::Grant permissions{control, audio};
    if (!m_host.grant(m_clock.elapsed(), permissions))
        return finish(tr("授权已失效，请重新连接。"));
    // Install the epoch before Grant so no legacy input can race the first
    // datagram. No key material is sent to view-only or legacy clients.
    if (control && !renewControl()) return;
    // A separate, TLS-provisioned key also works in view-only sessions.
    if (m_socket && lan::supportsVideoChannel(*m_socket)) {
        const auto key = VideoDatagram::newKey();
        if (!m_video.start(controlTransport(), true, key,
                           qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_FEC") != 1))
            return finish(tr("无法初始化视频通道，已断开。"));
        if (!send(Type::VideoKey, key)) return;
    }
    if (!send(Type::Grant, QByteArray(1, char(sr::wire::encodeGrant(permissions))))) {
        if (m_state != Idle) finish(tr("授权发送失败，已断开。"));
        return;
    }
    // Send the protection state immediately after Grant, before any media.
    if (m_locked && !notifyDesktopLock()) return;
    if (!m_primary) m_controllerId = QString::number(++m_nextController);
    transition(Sharing);
    if (m_state == Sharing && control && m_account.m_multiHost && m_account.m_host &&
        !m_account.m_sid.isEmpty())
        m_account.send({{"op", "controlGranted"}, {"sid", m_account.m_sid}});
    m_peerUpdate.announce();
}

void Session::reject()
{
    if (m_state != Authorizing) return;
    if (send(Type::Deny)) dropSocket(true);
    finish(tr("已拒绝本次请求"));
}

void Session::dropSocket(bool graceful)
{
    m_clipboard.configure(false, false);
    m_video.stop();
    m_retireAfter.clear();
    m_control.stop();
    m_buffer.clear();
    auto *s = std::exchange(m_socket, nullptr);
    if (!s) return;
    s->disconnect(this);
    if (graceful) {
        connect(s, &QSslSocket::disconnected, s, &QObject::deleteLater);
        QTimer::singleShot(1000, s, &QObject::deleteLater);
        s->disconnectFromHost();
    } else {
        s->abort();
        s->deleteLater();
    }
}

void Session::lost()
{
    if (!m_socket) return;
    if (m_peerUpdate.recover()) return;
    if (viaRelay() && (m_state == Registering || m_state == Listening || m_state == Connecting)) {
        finish(m_state == Registering ? tr("中继注册失败，请核对地址、端口和接入密钥。") :
               tr("中继连接失败，请检查服务、邀请有效期和连接码。"));
        return;
    }
    if (m_state == Listening) {
        dropSocket();
        if (++m_failures >= MaxAttempts) finish(tr("验证失败次数过多，请重新开启共享。"));
        else inform(tr("连接验证失败，仍在等待其他请求。"));
        return;
    }
    if (m_state == Connecting)
        finish(tr("连接失败，请核对地址、连接码及对方的防火墙设置。"));
    else
        finish(tr("连接已断开"));
}

bool Session::requestExit()
{
    if (state() != Sharing) return true;
    if (m_transfer.pickerOpen()) {
        inform(tr("请先完成或取消本机文件选择，再退出。"));
        return false;
    }
    // Another close request must never accept or prolong a pending prompt.
    if (!m_exitRemaining) {
        // Retire the file panel's input guard before showing the exit buttons.
        // The native picker above still requires a local decision.
        if (m_transfer.inputBlocked()) emit m_transfer.dismissRequested();
        m_exitRemaining = ExitSeconds;
        m_exitDeadline = m_clock.elapsed() + ExitSeconds * 1000;
        freezeControllers();
        emit exitRemainingChanged();
    }
    return false;
}

void Session::cancelExit()
{
    if (!m_exitRemaining) return;
    m_exitRemaining = 0;
    m_exitDeadline = 0;
    emit exitRemainingChanged();
}

bool Session::confirmExit()
{
    if (state() != Sharing || !m_exitRemaining || m_clock.elapsed() >= m_exitDeadline) {
        cancelExit();
        return false;
    }
    stop();
    return true;
}

bool Session::notifyDesktopLock()
{
    if (!m_socket || !lan::supportsDesktopLock(*m_socket)) return true;
    if (m_video.active()) m_video.fence();
    return send(Type::DesktopLock, QByteArray(1, m_locked ? char(1) : char(0)));
}

void Session::desktopState(bool locked, bool disconnected)
{
    locked = locked || disconnected;
    if (locked == m_locked && disconnected == m_disconnectedSession) return;
    const bool reattached = m_disconnectedSession && !disconnected;
    m_disconnectedSession = disconnected;
    m_locked = locked;
    for (auto *s : QList(m_others)) s->desktopState(locked, disconnected);
    if (disconnected) syncAvailability();
    if (locked) {
        // Only preserve a granted share or a same-account route which will
        // recheck trust on commit. Never carry a local consent prompt over lock.
        const bool incoming = m_state == Connecting && m_account.m_host && !m_account.m_assist;
        if (disconnected || (state() != Sharing && !incoming)) {
            stop();
        } else if (m_state == Sharing) {
            emit releaseRequested();
            m_audioRetry.stop();
            m_pendingAudio.clear();
            if (m_modeTimer.isActive()) {
                m_modeTimer.stop();
                reportDesktopMode(m_desktopRequest, {}, false);
            }
            m_transfer.cancel();
            if (m_transfer.inputBlocked()) emit m_transfer.dismissRequested();
        }
    }
    if (m_state == Sharing && notifyDesktopLock() && m_control.active()) renewControl();
    emit desktopChanged();
    emit audioChanged();
    syncAvailability();
    if (reattached && m_state == Idle && !m_account.online()) m_account.autoLogin();
}

void Session::stop()
{
    for (auto *s : QList(m_others)) s->stop();
    if (m_state != Idle) finish(tr("本次连接已结束"));
}

void Session::finish(const QString &reason)
{
    m_host.stop();
    m_viewer.stop();
    m_server.close();
    dropSocket();
    if (accountSession()) m_account.end();
    m_muted = false;
    m_route = Direct;
    m_adminKey.clear();
    m_room.clear();
    m_relay.clear();
    m_local = {};
    m_code.clear();
    m_peer.clear();
    transition(Idle);
    emit releaseRequested();
    inform(reason);
}

qint64 Session::queuedBytes() const
{
    return m_socket ? m_socket->bytesToWrite() + m_socket->encryptedBytesToWrite() : 0;
}

bool Session::send(Type type, QByteArrayView payload)
{
    if (!m_socket || !m_socket->isEncrypted()) return false;
    const auto data = wire::pack(type, payload);
    if (data.isEmpty() || queuedBytes() > wire::MaxJpeg + 1024 * 1024 || m_socket->write(data) != data.size()) {
        finish(tr("数据发送失败，已结束连接。"));
        return false;
    }
    return true;
}

void Session::receive()
{
    if (m_socket && (m_route == Challenge || m_route == Reply)) return relayRead();
    if (!m_socket || !m_socket->isEncrypted()) return;
    auto *source = m_socket;
    while (m_socket == source && source->bytesAvailable()) {
        const auto chunk = source->read(64 * 1024);
        if (chunk.isEmpty()) break;
        m_buffer.append(chunk);
        while (m_socket == source) {
            wire::Message msg{};
            auto r = wire::take(m_buffer, msg);
            if (r == wire::Result::NeedMore) {
                const int allowed = m_state == Waiting && controlTransport() ? 32 : 0;
                if ((m_state != Viewing && m_state != Sharing && m_buffer.size() > wire::HeaderSize + allowed)
                    || (m_state == Sharing && m_buffer.size() > wire::HeaderSize + sr::wire::MaxFile))
                    finish(tr("收到无效消息，已断开。"));
                break;
            }
            if (r == wire::Result::Invalid || !handle(msg)) {
                finish(tr("对方发送了无效或未授权的消息，已断开。"));
                return;
            }
        }
    }
}

bool Session::handle(const wire::Message &msg)
{
    if (msg.type == Type::ClipboardState || msg.type == Type::ClipboardChunk)
        return clipboardNegotiated() && m_clipboard.receive(msg.type, msg.payload);
    const auto now = m_clock.elapsed();
    if (msg.type == Type::VideoKey) {
        return m_state == Waiting && m_socket && lan::supportsVideoChannel(*m_socket)
            && m_video.start(controlTransport(), false, msg.payload);
    }
    if (msg.type == Type::VideoIndex || msg.type == Type::VideoBackup)
        return m_state == Viewing && m_video.receive(msg.type, msg.payload);
    if (msg.type == Type::FrameAck && m_video.active())
        return m_state == Sharing && m_video.receive(msg.type, msg.payload);
    if (msg.type == Type::VideoRepair)
        return m_state == Sharing && m_video.receive(msg.type, msg.payload);
    if (msg.type == Type::Frame && m_video.active()) return false;
    if (msg.type == Type::ControlKey) {
        auto *transport = controlTransport();
        const bool first = m_state == Waiting && !m_control.active();
        const bool renewal = m_state == Viewing && m_viewer.control() && m_control.active();
        return transport && (first || renewal) && m_control.start(transport, false, msg.payload);
    }
    if (msg.type == Type::ControlFallback) {
        if (!m_control.active() || !controlAllowed()) return false;
        m_control.receiveFallback(msg.payload);
        return true;
    }
    if (m_control.active() && (msg.type == Type::Input || msg.type == Type::Release)) return false;
    if (m_state == Waiting || m_state == Viewing) return handleViewer(msg, now);
    return m_state == Sharing && handleHost(msg, now);
}

bool Session::handleHost(const wire::Message &msg, qint64 now)
{
    using Action = Host::Action;
    const auto event = m_host.receive({msg.type, wire::bytes(msg.payload)}, now,
        {m_locked || m_peerUpdate.busy(), m_transfer.inputBlocked(), m_transfer.pickerOpen()});
    // Keep ACKs and heartbeat traffic flowing. Do not queue input during
    // lock or forward it to a file dialog on the user's desktop.
    switch (event.action) {
    case Action::Invalid: return false;
    case Action::Ignore: return true;
    case Action::VideoFallback:
        // Host has disabled HEVC. The capture worker forces a new picture
        // on a codec transition, even when DXGI reports a static desktop.
        qCDebug(sessionVideo) << "Viewer requested H.264";
        return true;
    case Action::File: return m_transfer.receive(msg.payload, m_locked || m_primary || additionalSessions());
    case Action::PeerUpdate: return m_peerUpdate.receive(msg);
    case Action::Pong: return send(Type::Pong);
    case Action::FrameAcknowledged: {
        // Only frames in the rejected chain are retired without display.
        // A local encode failure may have already put an AVC IDR in flight.
        const auto pending = m_host.stream().pendingCount();
        const auto seq = m_sentFrame - pending;
        const bool rejectedHevc = !m_host.hevcNegotiated() && seq <= m_lastHevcFrame;
        if (sessionVideo().isDebugEnabled()) {
            const auto sent = m_traceSentUs[seq % m_traceSentUs.size()];
            qCDebug(sessionVideo).nospace() << "ack seq=" << seq
                << " send_to_ack_us=" << (sent < 0 ? -1 : m_clock.nsecsElapsed() / 1000 - sent)
                << " pending=" << pending << " queued_bytes=" << queuedBytes();
        }
        if (!rejectedHevc) ++m_frames;
        emit frameAcknowledged(rejectedHevc);
        return true;
    }
    case Action::DisplayLimit:
        m_pendingDisplay = pixels(event.size);
        if (!m_displayTimer.isActive()) m_displayTimer.start();
        return true;
    case Action::DesktopMode:
        if (m_locked || m_primary || additionalSessions()) {
            reportDesktopMode(pixels(event.size), {}, false);
            return true;
        }
        m_desktopRequest = pixels(event.size);
        if (!m_modeTimer.isActive())
            m_modeTimer.start(int(std::max<qint64>(250, m_nextModeAt - now)));
        return true;
    case Action::Release:
        emit releaseRequested();
        return true;
    case Action::InputBlocked:
        if (!m_locked) inputBlocked();
        return true;
    case Action::Text: {
        if (!acceptInput(nullptr)) return true;
        QString text(msg.payload.size() / 2, Qt::Uninitialized);
        qFromBigEndian<quint16>(msg.payload.constData(), text.size(), text.data());
        emit textReceived(text);
        return true;
    }
    case Action::Input: {
        const wire::Input input(event.input);
        if (!acceptInput(&input)) return true;
        if (group()->m_managing) emit controllerPanelInput(input);
        else emit inputReceived(input);
        return true;
    }
    case Action::FilePanelInput:
        if (!m_managing && !pendingController()) emit filePanelInput(wire::Input(event.input));
        return true;
    }
    return false;
}

bool Session::handleViewer(const wire::Message &msg, qint64 now)
{
    using Action = Viewer::Action;
    const auto event = m_viewer.receive({msg.type, wire::bytes(msg.payload)}, now);
    switch (event.action) {
    case Action::CursorShape: // Only the mobile viewer offers this extension.
    case Action::Invalid: return false;
    case Action::Deny:
        finish(tr("对方拒绝了请求或未及时确认。"));
        return true;
    case Action::Grant:
        if (m_control.active() != (m_viewer.control() && controlTransport())) return false;
        if (m_video.active() != (m_socket && lan::supportsVideoChannel(*m_socket))) return false;
        if (m_peerUpdate.reconnecting()) {
            m_peerUpdate.m_phase = PeerUpdate::Verifying;
            m_peerUpdate.m_version.clear();
            emit m_peerUpdate.changed();
            if (m_state != Waiting || m_viewer.phase() != Viewer::Phase::Viewing) return true;
        }
        transition(Viewing);
        return true;
    case Action::DesktopLock:
        // Both lock and unlock reset capture and start an independent picture.
        // Suppress pre-boundary indices even when their UDP payload is late.
        // Retire them behind any older in-progress decode, preserving ACK order.
        for (int i = m_video.fence(); i > 0; --i) {
            if (!m_viewer.oldestFrame()) {
                m_video.decoded(!m_hevcFailed);
                if (!send(Type::FrameAck)) return true;
            } else {
                if (m_retireAfter.size() >= sr::session::StreamControl::MaxFrames) return false;
                m_retireAfter.enqueue(m_viewer.latestFrame());
            }
        }
        if (remoteLocked()) {
            releaseInput();
            m_transfer.cancel();
            if (m_transfer.inputBlocked()) emit m_transfer.dismissRequested();
        }
        emit remoteLockChanged();
        emit displayCapabilityChanged();
        emit audioChanged();
        return true;
    case Action::File: return m_transfer.receive(msg.payload, remoteLocked());
    case Action::PeerUpdate: return m_peerUpdate.receive(msg);
    case Action::DesktopResult:
        m_desktopPixels = pixels(event.actual);
        emit desktopPixelsChanged();
        if (!event.current) return true;
        if (!event.success) {
            if (!event.requested.width) {
                inform(tr("被控端未能恢复原分辨率，请在被控端检查显示设置。"));
            } else {
                m_followDisplay = false;
                emit displayPreferenceChanged();
                inform(tr("被控端无法切换到 %1 × %2，请检查其支持的显示模式。")
                       .arg(event.requested.width).arg(event.requested.height));
            }
        } else if (event.requested.width) {
            inform(tr("被控端系统分辨率已设为 %1 × %2。").arg(event.actual.width).arg(event.actual.height));
        }
        return true;
    case Action::Pong: return true;
    case Action::Audio:
        if (!m_muted && !remoteLocked()) emit audioReceived(msg.payload);
        return true;
    case Action::AudioStopped:
        emit audioChanged();
        return true;
    case Action::Frame:
        m_videoBytes += msg.payload.size();
        if (sessionVideo().isDebugEnabled()) m_traceReceived.start();
        else m_traceReceived.invalidate();
        qCDebug(sessionVideo).nospace() << "rx seq=" << m_viewer.latestFrame()
            << " time_us=" << m_clock.nsecsElapsed() / 1000 << " bytes=" << msg.payload.size()
            << " pending=" << (m_viewer.latestFrame() - m_viewer.oldestFrame() + 1);
        if (event.hevc)
            emit frameReceived(msg.payload.sliced(sr::wire::HevcPrefix.size()), true);
        else
            emit frameReceived(msg.payload, false);
        return true;
    case Action::InputBlocked:
        inform(tr("Windows 未接受输入。请切回普通窗口。如需操作提升权限的任务管理器，请被控端在首页开启管理员模式后重新连接。"));
        return true;
    }
    return false;
}

bool Session::canSendFrame() const
{
    return m_state == Sharing && m_host.canSendFrame(m_clock.elapsed(), queuedBytes() + m_video.queuedBytes(), !m_pendingAudio.isEmpty());
}

void Session::sendFrame(const QByteArray &frame)
{
    if (!m_locked && canSendFrame()) deliverEncoded(frame);
}

void Session::deliverEncoded(const QByteArray &frame, bool refinement)
{
    // Admission happens before encoding. Once encoded, even if congestion has
    // changed, we must deliver this reference frame or stop the stream.
    if (m_state != Sharing) return;
    if (!m_host.encoded(m_clock.elapsed(), wire::bytes(frame), refinement)) {
        finish(tr("画面队列超限，已断开。"));
        return;
    }
    m_videoBytes += frame.size();
    const auto seq = ++m_sentFrame;
    if (sr::wire::isHevcFrame(wire::bytes(frame))) m_lastHevcFrame = seq;
    const auto sent = sessionVideo().isDebugEnabled() ? m_clock.nsecsElapsed() / 1000 : -1;
    m_traceSentUs[seq % m_traceSentUs.size()] = sent;
    const bool sentFrame = m_video.active()
        ? m_video.sendFrame(frame, m_host.stream().current().bitrateKbps)
        : send(Type::Frame, frame);
    if (!sentFrame && m_state == Sharing) return finish(tr("视频发送失败，已断开。"));
    if (sentFrame) {
        qCDebug(sessionVideo).nospace() << "tx seq=" << seq << " time_us=" << sent
            << " bytes=" << frame.size() << " pending=" << m_host.stream().pendingCount()
            << " queued_bytes=" << queuedBytes() + m_video.queuedBytes() << " level=" << m_host.stream().level()
            << " refinement=" << refinement;
    }
}

void Session::frameDecoded()
{
    completeFrame(m_viewer.oldestFrame());
}

void Session::completeFrame(Viewer::FrameId frame, bool decoded)
{
    if (m_state != Viewing || !m_viewer.decoded(frame, m_clock.elapsed())) return;
    // In-flight frames from a rejected HEVC chain still own FIFO slots.
    // Do not count them as successful decodes or confirm a pending update.
    if (decoded) ++m_frames;
    m_video.decoded(decoded);
    if (!send(Type::FrameAck)) return;
    while (!m_retireAfter.isEmpty() && m_retireAfter.head() == frame) {
        m_retireAfter.dequeue();
        m_video.decoded(!m_hevcFailed);
        if (!send(Type::FrameAck)) return;
    }
    if (decoded && !remoteLocked()) m_peerUpdate.frameDecoded();
}

bool Session::offerHevc(bool host) const
{
    // Only a viewer needs a hardware decoder. Encoders are tried lazily
    // with the actual capture size and bitrate after consent.
    return codecMode() == 0 && (host || codec::VideoDecoder::supportsHevc());
}

codec::VideoSettings Session::videoSettings() const
{
    const auto s = m_host.stream().current();
    return {m_keepTextSize ? 1080 : s.height, s.fps, s.bitrateKbps, s.hardware, s.jpegOnly,
            m_state == Sharing ? m_displayLimit : QSize{}, m_keepTextSize, m_host.stream().adaptive(),
            m_host.hevcNegotiated() && !m_hevcFailed};
}

void Session::requestDisplay(QSize limit)
{
    if (m_state != Viewing) return;
    if (const auto bytes = m_viewer.requestDisplay(dimensions(limit)))
        send(Type::DisplayLimit, viewBytes(*bytes));
}

void Session::requestDesktopMode(QSize pixels)
{
    if (m_state != Viewing) return;
    if (const auto bytes = m_viewer.requestDesktopMode(dimensions(pixels)))
        send(Type::DesktopMode, viewBytes(*bytes));
}

void Session::reportDesktopMode(QSize requested, QSize actual, bool success)
{
    if (m_state != Sharing || !canSwitchDisplay()) return;
    auto bytes = wire::encodeDisplayLimit(requested);
    if (bytes.isEmpty()) return;
    auto dimensions = wire::encodeDisplayLimit(actual);
    if (dimensions.isEmpty()) dimensions = QByteArray(4, '\0');
    send(Type::DesktopResult, bytes + dimensions + char(success));
}

void Session::configureVideo(int height, int fps, int mbps, int mode, bool adaptive)
{
    if (state() != Idle) return;
    // Keep the existing SDK hardware/software/JPEG modes. Mode 3 is a
    // local override that uses hardware but omits HEVC from negotiation.
    const auto s = sr::session::VideoSettings::fromOptions(height, fps, mbps, mode == 3 ? 0 : mode);
    if (!s || !m_host.configure(*s, adaptive)) return;
    m_codecMode = mode;
    emit profileChanged();
    emit statsChanged();
}

QString Session::streamInfo() const
{
    const auto s = videoSettings();
    auto text = tr("%1p · %2 fps · %3 Mbps").arg(s.height).arg(s.fps)
        .arg(s.bitrateKbps / 1000.0, 0, 'g', 3);
    if (m_host.stream().level()) text += tr(" · 已降档 %1/6").arg(m_host.stream().level());
    if (m_state == Sharing && m_host.stream().delay() >= 0)
        text += tr(" · 帧确认 %1 ms").arg(m_host.stream().delay());
    return text;
}

void Session::setBackend(const QString &backend)
{
    if (backend == m_backend) return;
    m_backend = backend;
    emit statsChanged();
}

void Session::sendAudio(const QByteArray &packet)
{
    if (m_locked || m_state != Sharing || !m_host.allowAudio(wire::bytes(packet))) return;
    // A single large video frame can briefly fill Qt's socket buffer. Give
    // audio first use of the next free space, but never replay a long backlog.
    constexpr int slotsAvailable = 3;
    if (m_pendingAudio.size() == slotsAvailable) m_pendingAudio.dequeue();
    m_pendingAudio.enqueue({packet, m_clock.elapsed() + slotsAvailable * audio::PacketQueue::PeriodMs});
    flushAudio();
}

void Session::flushAudio()
{
    // The local TLS pipe can drain even while the peer has stopped receiving.
    // Never accumulate seconds of expired audio ahead of the recovery frame.
    if (m_state == Sharing && m_host.stream().feedbackLate(m_clock.elapsed()))
        m_pendingAudio.clear();
    while (m_state == Sharing && m_host.audio() && !m_pendingAudio.isEmpty()) {
        if (m_pendingAudio.head().expires <= m_clock.elapsed()) {
            m_pendingAudio.dequeue();
        } else if (queuedBytes() >= m_host.stream().audioQueueLimit()) {
            if (!m_audioRetry.isActive()) m_audioRetry.start(5);
            return;
        } else if (!send(Type::Audio, m_pendingAudio.dequeue().data)) return;
    }
    m_audioRetry.stop();
}

void Session::setMuted(bool muted)
{
    if (m_state != Viewing || !m_viewer.audio() || m_muted == muted) return;
    m_muted = muted;
    emit audioChanged();
}

void Session::stopAudio()
{
    if (m_state != Sharing || !m_host.stopAudio()) return;
    m_audioRetry.stop();
    m_pendingAudio.clear();
    emit audioChanged();
    send(Type::AudioStopped);
}

Punch *Session::controlTransport() const
{
    return m_socket && m_account.m_route && lan::supportsControlChannel(*m_socket)
        ? m_account.m_route->punch() : nullptr;
}

bool Session::renewControl()
{
    auto *transport = controlTransport();
    if (!transport || !m_host.control()) return true;
    const auto key = ControlChannel::newKey();
    if (!m_control.start(transport, true, key)) {
        finish(tr("无法初始化控制通道，已断开。"));
        return false;
    }
    return send(Type::ControlKey, key);
}

void Session::sendControl(Type type, QByteArrayView payload)
{
    if (!m_control.active()) send(type, payload);
    else if (!m_control.send(type, payload)) finish(tr("控制数据发送失败，已断开。"));
}

void Session::sendInput(const wire::Input &event)
{
    if (m_state != Viewing) return;
    if (const auto bytes = m_viewer.input(event, m_transfer.inputBlocked() || m_peerUpdate.busy()))
        sendControl(Type::Input, viewBytes(*bytes));
}

void Session::releaseInput()
{
    if (m_state == Viewing && m_viewer.canRelease()) sendControl(Type::Release);
}

void Session::inputBlocked()
{
    if (m_state == Sharing && m_host.warnInputBlocked(m_clock.elapsed())) send(Type::InputBlocked);
}

void Session::tick()
{
    if (m_peerUpdate.tick()) return;
    const auto now = m_clock.elapsed();
    if (m_exitRemaining) {
        const int left = int(qMax<qint64>(0, m_exitDeadline - now + 999) / 1000);
        if (left != m_exitRemaining) {
            m_exitRemaining = left;
            emit exitRemainingChanged();
        }
    }
    const auto timer = m_viewer.tick(now);
    const auto hostTimer = m_host.tick(now);
    if (timer == Viewer::Timer::ConnectTimeout && !accountSession()) {
        lost();
    } else if (timer == Viewer::Timer::ConnectTimeout || (m_state == Connecting
               && m_account.m_host && now - m_since >= Viewer::RouteMs)) {
        finish(tr("自动连接超时，请稍后再试。"));
    } else if (m_state == Listening && !remaining()) {
        finish(tr("连接码已过期，共享已关闭。"));
    } else if (((m_state == Listening && m_route != Reply) || m_state == Registering) && m_socket
               && now - m_handshakeAt > Viewer::HandshakeMs) {
        lost();
    } else if (hostTimer == Host::Timer::ConsentTimeout) {
        reject();
    } else if (timer == Viewer::Timer::WaitTimeout) {
        finish(tr("等待确认超时，已断开。"));
    } else if (m_state == Sharing || m_state == Viewing) {
        if (timer == Viewer::Timer::Unresponsive || hostTimer == Host::Timer::Unresponsive || m_video.stalled()) {
            finish(tr("网络或画面响应超时，已断开。"));
            return;
        }
        if (timer == Viewer::Timer::Ping && !send(Type::Ping)) return;
        if (now - m_sampleAt >= 1000) {
            if (m_state == Sharing) {
                const auto &stream = m_host.stream();
                const int previous = stream.level();
                m_host.sample(now, queuedBytes() + m_video.queuedBytes(), now - m_sampleAt);
                // Enter only on a network downshift. Losing the native
                // encoder or sustained loss of text can release the extra
                // pixels, but changing content alone cannot re-enter.
                m_keepTextSize = (previous < 4 || m_keepTextSize) && m_textDesktop
                    && stream.level() == 4 && stream.estimatedKbps()
                    && stream.target().height >= 1080 && stream.current().bitrateKbps >= 1600;
            }
            m_throughput = int(8 * m_videoBytes / (now - m_sampleAt));
            m_videoBytes = 0;
            m_fps = qRound(1000.0 * m_frames / (now - m_sampleAt));
            m_frames = 0;
            m_sampleAt = now;
        }
    }
    emit statsChanged();
}
