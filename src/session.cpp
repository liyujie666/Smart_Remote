#include "session.h"
#include "audio.h"
#include "relayprotocol.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QNetworkProxy>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <algorithm>
#include <utility>

using wire::Type;
using sr::session::Viewer;
namespace {
constexpr int InviteSeconds = 300;
constexpr int ConsentSeconds = Viewer::ConsentSeconds;
constexpr int ExitSeconds = 15;
constexpr int MaxAttempts = 5;
QString preferencesPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/preferences.ini";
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
    m_clock.start();
    m_audioRetry.setSingleShot(true);
    m_audioRetry.setTimerType(Qt::PreciseTimer);
    connect(&m_audioRetry, &QTimer::timeout, this, &Session::flushAudio);
    connect(this, &Session::stateChanged, this, &Session::routeChanged);
    m_transfer.setTransport([this](const QByteArray &data) {
        return (m_state == Sharing || m_state == Viewing) && send(Type::File, data);
    }, [this] {
        const auto now = m_clock.elapsed();
        if (!m_socket || !m_pendingAudio.isEmpty() || queuedBytes() >= 65536 || now < m_nextFileChunk)
            return false;
        // Leave room for the interactive stream on a congested connection.
        const int delay = m_state == Sharing ? m_stream.delay() : latency();
        const auto level = std::max(m_state == Sharing ? m_stream.level() : 0,
                                    delay > 180 ? 4 : delay > 90 ? 2 : 0);
        m_nextFileChunk = now + (level ? 8LL << level : 0);
        return true;
    });
    connect(&m_transfer, &FileTransfer::inputBlockedChanged, this, [this] {
        if (!m_transfer.inputBlocked()) return;
        if (m_state == Sharing) emit releaseRequested();
        else releaseInput();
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
    if (m_state != Idle || m_adminPending) return;
    QSettings settings(preferencesPath(), QSettings::IniFormat);
    settings.setValue("adminOnStart", enabled);
    settings.sync();
    if (settings.status() != QSettings::NoError) inform(tr("启动偏好保存失败。"));
    emit adminPreferenceChanged();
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

void Session::setElevated(bool elevated)
{
    if (m_state != Idle || m_elevated == elevated) return;
    m_elevated = elevated;
    emit elevationChanged();
}

void Session::requestAdminRestart()
{
    if (m_state != Idle || m_elevated || m_account.busy() || m_adminPending) return;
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
    if (m_state != Idle) return;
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
    QGuiApplication::clipboard()->setText(text);
    inform(tr("已复制到剪贴板"));
}

void Session::transition(State next)
{
    const auto now = m_clock.elapsed();
    if (next == Connecting && !m_account.m_host) {
        m_viewer.begin(now, accountSession());
    } else if (next == Waiting) {
        if (!m_socket || !m_viewer.connected(now, {lan::supportsDesktopMode(*m_socket),
                lan::supportsPeerUpdate(*m_socket), m_peerUpdate.reconnecting()}))
            return finish(tr("连接状态异常，已断开。"));
    } else if (next != Viewing) {
        m_viewer.stop();
    }
    m_state = next;
    if (next == Idle) m_peerUpdate.reset();
    cancelExit();
    m_since = now;
    m_lastPeer = m_sampleAt = m_since;
    m_lastWarning = m_since - 5000;
    m_frames = m_fps = 0;
    m_videoBytes = m_throughput = 0;
    m_audioRetry.stop();
    m_pendingAudio.clear();
    m_nextFileChunk = 0;
    m_displayTimer.stop();
    m_displayLimit = m_pendingDisplay = {};
    m_displayNegotiated = (next == Sharing || next == Viewing) && m_socket
        && lan::supportsDisplayLimit(*m_socket);
    m_modeTimer.stop();
    m_nextModeAt = 0;
    m_desktopRequest = m_desktopPixels = {};
    m_desktopNegotiated = m_displayNegotiated && lan::supportsDesktopMode(*m_socket);
    m_stream.reset(m_stream.target(), adaptive());
    m_backend.clear();
    m_transfer.setActive(next == Sharing || next == Viewing);
    if (next == Idle) m_tick.stop();
    else m_tick.start();
    emit stateChanged();
    emit desktopPixelsChanged();
    emit audioChanged();
    emit statsChanged();
}

void Session::hostRelay(const QString &address, const QString &adminHex)
{
    if (m_state != Idle) return;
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
    if (m_state == Idle) connectRelay(address, code, {});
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
    if (!lan::initTls() || !lan::configure(socket, secret, host)) {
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
    if (m_state != Idle) return;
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
    if (m_state != Idle) return;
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
    if (!lan::configure(socket, key, false)) {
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
        || !lan::configure(socket, m_peerUpdate.restoring() ? m_peerUpdate.m_key : lan::normalizeCode(m_code), true)) {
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
            grant(true, m_peerUpdate.m_audio);
            emit m_peerUpdate.changed();
            inform(tr("已恢复更新前的控制连接，本次以普通权限运行。"));
        } else transition(Authorizing);
    } else if (m_state == Connecting) {
        transition(Waiting);
    } else {
        finish(tr("邀请已失效，请重新连接。"));
    }
}

void Session::approve(bool control, bool audio, bool trust, bool trustAdmin)
{
    if (m_state != Authorizing) return;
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
    if (!send(Type::Grant, QByteArray(1, char(sr::wire::encodeGrant({control, audio}))))) return;
    m_hostControl = control;
    m_hostAudio = audio;
    transition(Sharing);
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
    if (m_state != Sharing) return true;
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
        emit releaseRequested();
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
    if (m_state != Sharing || !m_exitRemaining || m_clock.elapsed() >= m_exitDeadline) {
        cancelExit();
        return false;
    }
    stop();
    return true;
}

void Session::stop()
{
    if (m_state != Idle) finish(tr("本次连接已结束"));
}

void Session::finish(const QString &reason)
{
    m_server.close();
    dropSocket();
    if (accountSession()) m_account.end();
    m_hostControl = false;
    m_hostAudio = m_muted = false;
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
                if ((m_state != Viewing && m_state != Sharing && m_buffer.size() > wire::HeaderSize)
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
    const auto now = m_clock.elapsed();
    if ((m_state == Waiting || m_state == Viewing)
        && !m_viewer.receive({msg.type, wire::bytes(msg.payload)}, now)) return false;
    if (m_state == Waiting) {
        if (msg.type == Type::Deny) {
            finish(tr("对方拒绝了请求或未及时确认。"));
            return true;
        }
        if (m_peerUpdate.reconnecting()) {
            m_peerUpdate.m_phase = PeerUpdate::Verifying;
            m_peerUpdate.m_version.clear();
            emit m_peerUpdate.changed();
            if (m_state != Waiting || m_viewer.phase() != Viewer::Phase::Viewing) return true;
        }
        transition(Viewing);
        return true;
    }
    if ((m_state == Viewing || m_state == Sharing) && msg.type == Type::File)
        return m_transfer.receive(msg.payload);
    if (msg.type >= Type::HostVersion && msg.type <= Type::RestartAck)
        return controlAllowed() && m_socket && lan::supportsPeerUpdate(*m_socket) && m_peerUpdate.receive(msg);
    if (m_state == Sharing) {
        if (msg.type == Type::Ping) {
            m_lastPeer = now;
            return send(Type::Pong);
        }
        if (msg.type == Type::FrameAck && m_stream.ack(now)) {
            ++m_frames;
            emit frameAcknowledged();
            return true;
        }
        if (msg.type == Type::DisplayLimit && m_displayNegotiated) {
            const auto limit = wire::decodeDisplayLimit(msg.payload);
            if (!limit) return false;
            m_pendingDisplay = *limit;
            if (!m_displayTimer.isActive()) m_displayTimer.start();
            return true;
        }
        if (!m_hostControl) return false;
        // Never interpret a v0.6.1 video limit as permission to change Windows.
        if (msg.type == Type::DesktopMode && m_desktopNegotiated) {
            const auto requested = wire::decodeDisplayLimit(msg.payload);
            if (!requested) return false;
            m_desktopRequest = *requested;
            if (!m_modeTimer.isActive())
                m_modeTimer.start(int(std::max<qint64>(250, m_nextModeAt - now)));
            return true;
        }
        if (msg.type == Type::Release) {
            emit releaseRequested();
            return true;
        }
        if (msg.type == Type::Input) {
            const auto event = wire::Input::decode(msg.payload);
            if (!event) return false;
            if (m_peerUpdate.busy()) return true;
            // A local file/folder chooser is private. The progress panel only
            // needs to protect the host's own file actions, not the desktop.
            if (!m_transfer.inputBlocked()) emit inputReceived(*event);
            else if (!m_transfer.pickerOpen()) emit filePanelInput(*event);
            return true;
        }
    }
    if (m_state == Viewing) {
        if (msg.type == Type::DesktopResult && canSwitchDisplay()) {
            const auto bytes = QByteArrayView(msg.payload);
            const auto requested = wire::decodeDisplayLimit(bytes.first(4));
            const auto actual = wire::decodeDisplayLimit(bytes.sliced(4, 4));
            if (!requested || !actual || quint8(bytes[8]) > 1) return false;
            m_desktopPixels = *actual;
            emit desktopPixelsChanged();
            if (*requested != m_desktopRequest) return true;
            if (!bytes[8] || (!requested->isEmpty() && *actual != *requested)) {
                if (requested->isEmpty()) {
                    inform(tr("被控端未能恢复原分辨率，请在被控端检查显示设置。"));
                } else {
                    m_desktopRequest = {};
                    m_followDisplay = false;
                    emit displayPreferenceChanged();
                    inform(tr("被控端无法切换到 %1 × %2，请检查其支持的显示模式。")
                           .arg(requested->width()).arg(requested->height()));
                }
            } else if (!requested->isEmpty()) {
                inform(tr("被控端系统分辨率已设为 %1 × %2。").arg(actual->width()).arg(actual->height()));
            }
            return true;
        }
        if (msg.type == Type::Pong) return true;
        if (msg.type == Type::Audio) {
            if (!m_muted) emit audioReceived(msg.payload);
            return true;
        }
        if (msg.type == Type::AudioStopped) {
            emit audioChanged();
            return true;
        }
        if (msg.type == Type::Frame) {
            m_videoBytes += msg.payload.size();
            emit frameReceived(msg.payload);
            return true;
        }
        if (msg.type == Type::InputBlocked) {
            inform(tr("Windows 未接受输入。请切回普通窗口。如需操作提升权限的任务管理器，请被控端在首页开启管理员模式后重新连接。"));
            return true;
        }
    }
    return false;
}

bool Session::canSendFrame() const
{
    return m_state == Sharing && m_pendingAudio.isEmpty()
        && m_stream.ready(m_clock.elapsed(), queuedBytes());
}

void Session::sendFrame(const QByteArray &frame)
{
    if (canSendFrame()) deliverEncoded(frame);
}

void Session::deliverEncoded(const QByteArray &frame)
{
    // Admission happens before encoding. Once encoded, even if congestion has
    // changed, we must deliver this reference frame or stop the stream.
    if (m_state != Sharing) return;
    if (!m_stream.push(m_clock.elapsed(), frame.size(), frame.startsWith("\xff\xd8"))) {
        finish(tr("画面队列超限，已断开。"));
        return;
    }
    m_videoBytes += frame.size();
    send(Type::Frame, frame);
}

void Session::frameDecoded()
{
    completeFrame(m_viewer.oldestFrame());
}

void Session::completeFrame(Viewer::FrameId frame)
{
    if (m_state != Viewing || !m_viewer.decoded(frame, m_clock.elapsed())) return;
    ++m_frames;
    if (send(Type::FrameAck)) m_peerUpdate.frameDecoded();
}

codec::VideoSettings Session::videoSettings() const
{
    auto settings = m_stream.current();
    if (m_state == Sharing) settings.displayLimit = m_displayLimit;
    return settings;
}

void Session::requestDisplay(QSize limit)
{
    if (limit.isNull()) limit = {};
    if (m_state != Viewing || !m_displayNegotiated || m_displayLimit == limit) return;
    const auto bytes = wire::encodeDisplayLimit(limit);
    if (!bytes.isEmpty() && send(Type::DisplayLimit, bytes)) m_displayLimit = limit;
}

void Session::requestDesktopMode(QSize pixels)
{
    if (pixels.isNull()) pixels = {};
    if (m_state != Viewing || !canSwitchDisplay() || m_desktopRequest == pixels) return;
    const auto bytes = wire::encodeDisplayLimit(pixels);
    if (!bytes.isEmpty() && send(Type::DesktopMode, bytes)) m_desktopRequest = pixels;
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
    if (m_state != Idle) return;
    const auto s = sr::session::VideoSettings::fromOptions(height, fps, mbps, mode);
    if (!s) return;
    m_stream.reset({s->height, s->fps, s->bitrateKbps, s->hardware, s->jpegOnly}, adaptive);
    emit profileChanged();
    emit statsChanged();
}

QString Session::streamInfo() const
{
    const auto s = videoSettings();
    auto text = tr("%1p · %2 fps · %3 Mbps").arg(s.height).arg(s.fps)
        .arg(s.bitrateKbps / 1000.0, 0, 'g', 3);
    if (m_stream.level()) text += tr(" · 已降档 %1/6").arg(m_stream.level());
    if (m_state == Sharing && m_stream.delay() >= 0)
        text += tr(" · 帧确认 %1 ms").arg(m_stream.delay());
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
    if (m_state != Sharing || !m_hostAudio || !audio::validPacket(packet)) return;
    // A single large video frame can briefly fill Qt's socket buffer. Give
    // audio first use of the next free space, but never replay a long backlog.
    constexpr int slotsAvailable = 3;
    if (m_pendingAudio.size() == slotsAvailable) m_pendingAudio.dequeue();
    m_pendingAudio.enqueue({packet, m_clock.elapsed() + slotsAvailable * audio::PacketQueue::PeriodMs});
    flushAudio();
}

void Session::flushAudio()
{
    while (m_state == Sharing && m_hostAudio && !m_pendingAudio.isEmpty()) {
        if (m_pendingAudio.head().expires <= m_clock.elapsed()) {
            m_pendingAudio.dequeue();
        } else if (queuedBytes() >= m_stream.audioQueueLimit()) {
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
    if (m_state != Sharing || !m_hostAudio) return;
    m_hostAudio = false;
    m_audioRetry.stop();
    m_pendingAudio.clear();
    emit audioChanged();
    send(Type::AudioStopped);
}

void Session::sendInput(const wire::Input &event)
{
    if (m_state == Viewing && m_viewer.canSendInput(m_transfer.inputBlocked() || m_peerUpdate.busy()))
        send(Type::Input, event.encode());
}

void Session::releaseInput()
{
    if (m_state == Viewing && m_viewer.control()) send(Type::Release);
}

void Session::inputBlocked()
{
    if (m_state == Sharing && m_hostControl && m_clock.elapsed() - m_lastWarning > 3000) {
        m_lastWarning = m_clock.elapsed();
        send(Type::InputBlocked);
    }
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
    } else if (m_state == Authorizing && !remaining()) {
        reject();
    } else if (timer == Viewer::Timer::WaitTimeout) {
        finish(tr("等待确认超时，已断开。"));
    } else if (m_state == Sharing || m_state == Viewing) {
        if (timer == Viewer::Timer::Unresponsive || (m_state == Sharing &&
            (now - m_lastPeer > sr::session::LivenessMs || m_stream.stalled(now)))) {
            finish(tr("网络或画面响应超时，已断开。"));
            return;
        }
        if (timer == Viewer::Timer::Ping && !send(Type::Ping)) return;
        if (now - m_sampleAt >= 1000) {
            if (m_state == Sharing) m_stream.sample(now, queuedBytes(), now - m_sampleAt);
            m_throughput = int(8 * m_videoBytes / (now - m_sampleAt));
            m_videoBytes = 0;
            m_fps = qRound(1000.0 * m_frames / (now - m_sampleAt));
            m_frames = 0;
            m_sampleAt = now;
        }
    }
    emit statsChanged();
}
