#include "peerupdate.h"
#include "relayprotocol.h"
#include "session.h"
#include "updater.h"
#include <QCoreApplication>
#include <QDateTime>
#include <algorithm>

using wire::Type;

namespace {
constexpr int DownloadTimeout = 45000;
constexpr int RestartTimeout = 120000;
}

PeerUpdate::PeerUpdate(Session &session) : s(session), m_localVersion(QStringLiteral(SMART_REMOTE_VERSION))
{
    connect(s.account(), &Account::updatePrepared, this, [this](const QJsonObject &login) {
        if (s.state() != Session::Sharing || m_phase != Preparing) return;
        if (login.isEmpty()) return installationFailed();
        sendRestart(login);
    });
}

void PeerUpdate::setUpdater(Updater *updater)
{
    if (m_updater) m_updater->disconnect(this);
    m_updater = updater;
    if (updater) connect(updater, &Updater::changed, this, &PeerUpdate::downloadChanged);
}

bool PeerUpdate::usingHubRelay() const
{
    return s.accountSession() && s.account()->stage() != "lan";
}

PeerUpdate::Availability PeerUpdate::availability() const
{
    if (!m_updater || !m_updater->installed()) return Portable;
    if (!m_updater->allowPeerUpdates() || m_resumed) return Disabled;
    if (s.elevated() && !m_updater->hasStandardLauncher()) return Administrator;
    if ((s.account()->online() && !s.account()->m_updateLogin) ||
        (usingHubRelay() && s.account()->updateRelay().isEmpty())) return OldHub;
    return Supported;
}

void PeerUpdate::announce()
{
    if (s.state() == Session::Sharing && s.controlAllowed() && s.m_socket &&
        lan::supportsPeerUpdate(*s.m_socket))
        s.send(Type::HostVersion, QByteArray(1, char(availability())) + m_localVersion.toLatin1());
}

bool PeerUpdate::offered() const
{
    return s.state() == Session::Viewing && s.controlAllowed() && !busy() &&
        updates::newer(m_localVersion, m_version);
}

bool PeerUpdate::available() const { return offered() && !m_rolledBack && m_availability == Supported; }

int PeerUpdate::secondsLeft() const
{
    if (!m_restoring && !reconnecting() && !(m_phase == Restarting && s.state() == Session::Viewing))
        return -1;
    return int((m_deadline.remainingTime() + 999) / 1000);
}

QString PeerUpdate::detail() const
{
    switch (m_phase) {
    case Checking: return tr("正在检查 v%1 的签名清单…").arg(s.state() == Session::Sharing ? m_version : m_localVersion);
    case Downloading: return tr("正在下载更新包  %1%").arg(m_progress);
    case Preparing: return tr("正在校验文件，准备重启…");
    case Restarting: return tr("正在安装并重启客户端，稍后将自动重连。");
    case Reconnecting: return tr("正在自动重连，请保持窗口打开。");
    case Verifying: return tr("已重连，正在核对版本并等待第一帧画面…");
    case None: break;
    }
    if (m_rolledBack)
        return tr("已恢复控制，被控端仍为 v%1。请在被控端退出其他 Smart Remote（含托盘），重新连接后再试，或使用完整安装包。").arg(m_version);
    if (!m_retryDetail.isEmpty()) return m_retryDetail;
    switch (m_availability) {
    case Portable: return tr("被控端为便携版，请先在对方电脑安装正式版。");
    case Disabled: return tr("被控端已关闭远程更新。");
    case Administrator: return tr("请让被控端通过普通快捷方式启动后再更新。");
    case OldHub: return tr("请先将账号服务器升级至 v0.8.2 或更高版本，以便重启后恢复登录。");
    case Supported:
        if (s.accountSession() && (!s.account()->m_updateLogin ||
            (!usingHubRelay() && updates::newer("0.8.2", m_version))))
            return tr("更新后自动重连并切换到普通权限。此版本组合需要在被控端重新登录账号。");
        return tr("更新后自动重连，短暂停控并切换到普通权限。");
    }
    return {};
}

void PeerUpdate::reset()
{
    m_phase = None;
    m_progress = -1;
    m_version.clear();
    m_retryDetail.clear();
    m_key.clear();
    m_registration.clear();
    m_expectedPeer.clear();
    m_address.clear();
    m_relay.clear();
    m_availability = Supported;
    m_restoring = m_audio = m_acknowledged = false;
    m_resumed = m_rolledBack = false;
    m_lastSecond = -1;
    s.account()->m_updateRequest.clear();
    if (m_updater) m_updater->abandonPeerUpdate();
    emit changed();
}

void PeerUpdate::request()
{
    if (!available()) return;
    if (s.transfer()->busy() || s.transfer()->inputBlocked())
        return s.inform(tr("请先完成文件传输并关闭文件面板。"));
    s.releaseInput();
    if (!s.send(Type::RequestUpdate, m_localVersion.toLatin1())) return;
    s.clearNotice();
    m_retryDetail.clear();
    m_phase = Checking;
    m_deadline = QDeadlineTimer(DownloadTimeout + 15000);
    emit changed();
}

void PeerUpdate::cancel()
{
    if (m_restoring || reconnecting() || m_phase == Restarting) {
        s.stop();
    } else if (busy() && s.state() == Session::Sharing) {
        report(Cancelled);
        complete(tr("已取消更新，连接继续。"));
    }
}

void PeerUpdate::complete(const QString &message)
{
    m_phase = None;
    m_progress = -1;
    m_acknowledged = false;
    m_key.clear();
    if (offered() && !m_rolledBack) m_retryDetail = message;
    if (s.state() == Session::Sharing) {
        s.account()->m_updateRequest.clear();
        m_version.clear();
        if (m_updater) m_updater->abandonPeerUpdate();
    }
    emit changed();
    s.inform(message);
}

void PeerUpdate::report(Status status, int percent)
{
    if (s.state() == Session::Sharing)
        s.send(Type::UpdateStatus, QByteArray(1, char(status)) + char(percent));
}

void PeerUpdate::installationFailed()
{
    if (s.state() != Session::Sharing || !busy()) return;
    const auto error = m_updater ? m_updater->error() : QString{};
    report(UpdateFailed);
    complete(error.isEmpty() ? tr("更新未能启动，当前连接继续。") : error);
}

bool PeerUpdate::receive(const wire::Message &message)
{
    const auto &data = message.payload;
    if (s.state() == Session::Sharing) {
        if (message.type == Type::RestartAck && m_phase == Restarting && !m_acknowledged) {
            if (m_deadline.hasExpired() || s.transfer()->busy() || s.transfer()->inputBlocked()
                || s.exitRemaining() || s.m_locked) {
                installationFailed();
                return true;
            }
            m_acknowledged = true;
            emit restartRequested();
            return true;
        }
        if (message.type != Type::RequestUpdate || busy()) return false;
        const auto target = QString::fromLatin1(data);
        if (!updates::newer(target, m_localVersion)) return false;
        if (availability() != Supported || s.additionalSessions() || s.exitRemaining() || s.transfer()->busy()
            || s.transfer()->inputBlocked() || s.m_locked) {
            report(HostBusy);
            return true;
        }
        emit s.releaseRequested();
        if (s.m_control.active() && !s.renewControl()) return false;
        m_version = target;
        m_phase = Checking;
        m_deadline = QDeadlineTimer(DownloadTimeout);
        emit changed();
        report(CheckingRelease);
        if (m_phase == Checking) m_updater->checkPeerVersion(target);
        return true;
    }
    if (s.state() != Session::Viewing) return false;
    if (message.type == Type::HostVersion && m_version.isEmpty()) {
        const auto version = QString::fromLatin1(data.sliced(1));
        if (!updates::validVersion(version) || quint8(data[0]) > OldHub) return false;
        m_availability = Availability(quint8(data[0]));
        m_version = version;
        emit changed();
        return true;
    }
    if (!busy() || reconnecting()) return false;
    if (message.type == Type::Restart && m_phase == Preparing) {
        if (lan::normalizeCode(QString::fromLatin1(data)) != data) return false;
        m_key = data;
        m_address = s.m_socket->peerAddress().toString();
        m_port = s.m_socket->peerPort();
        m_relay = usingHubRelay() ? s.account()->updateRelay() : s.m_relay;
        if (usingHubRelay() && m_relay.isEmpty()) return false;
        m_phase = Restarting;
        m_deadline = QDeadlineTimer(RestartTimeout);
        emit changed();
        return s.send(Type::RestartAck);
    }
    if (message.type != Type::UpdateStatus || quint8(data[1]) > 100) return false;
    const auto status = Status(quint8(data[0]));
    if (status == UpdateFailed || status == HostBusy || status == Cancelled) {
        complete(status == HostBusy && data[1] == 1 ? tr("本次需完整安装。请先退出被控端其他客户端（含托盘），当前连接继续。") :
            status == HostBusy ? tr("被控端正忙或暂不允许更新，请稍后再试。") :
            status == Cancelled ? tr("被控端已取消更新，连接继续。") :
            tr("被控端更新失败，当前连接继续。请检查被控端的网络连接和正式版更新包。"));
        return true;
    }
    if (status == CheckingRelease && m_phase == Checking) return true;
    if (status == GettingFile && (m_phase == Checking || m_phase == Downloading)) {
        m_phase = Downloading;
        m_progress = quint8(data[1]);
    } else if (status == PreparingInstall && m_phase == Downloading) {
        m_phase = Preparing;
        m_progress = -1;
    } else return false;
    m_deadline = QDeadlineTimer(DownloadTimeout + 15000);
    emit changed();
    return true;
}

void PeerUpdate::downloadChanged()
{
    if (!m_updater || s.state() != Session::Sharing || (m_phase != Checking && m_phase != Downloading)) return;
    switch (m_updater->phase()) {
    case Updater::Checking: return;
    case Updater::Available: return m_updater->download();
    case Updater::Downloading: {
        m_deadline = QDeadlineTimer(DownloadTimeout);
        const int percent = int(100 * m_updater->received() / m_updater->size());
        if (percent == m_progress && !m_progressAt.hasExpired()) return;
        m_progressAt = QDeadlineTimer(5000);
        m_progress = percent;
        m_phase = Downloading;
        report(GettingFile, percent);
        emit changed();
        return;
    }
    case Updater::Ready: return prepare();
    default: return installationFailed();
    }
}

void PeerUpdate::prepare()
{
    if (s.transfer()->busy() || s.transfer()->inputBlocked() || s.exitRemaining() || s.m_locked)
        return installationFailed();
    if (!m_updater->canReplaceRuntime()) {
        report(HostBusy, 1);
        return complete(tr("本次需完整安装，请先从托盘退出其他客户端或等待安装程序结束。当前连接继续。"));
    }
    m_phase = Preparing;
    m_progress = -1;
    m_deadline = QDeadlineTimer(10000);
    emit changed();
    report(PreparingInstall);
    if (s.state() != Session::Sharing) return;
    m_key = lan::normalizeCode(lan::newCode());
    m_relay = usingHubRelay() ? s.account()->updateRelay() : s.m_relay;
    if (s.account()->online()) {
        const bool reserve = usingHubRelay();
        if (reserve) m_registration = relay::nonce();
        if (!s.account()->prepareUpdate(reserve ? relay::room(m_key) : QByteArray{}, m_registration))
            installationFailed();
    } else sendRestart();
}

void PeerUpdate::sendRestart(const QJsonObject &login)
{
    if (!s.m_socket || !m_updater || m_phase != Preparing) return;
    const QJsonObject data{{"key", QString::fromLatin1(m_key)}, {"audio", s.audioAllowed()},
        {"login", login},
        {"ip", s.m_socket->localAddress().toString()}, {"port", int(s.m_socket->localPort())},
        {"peer", s.m_socket->peerAddress().toString()}, {"relay", m_relay},
        {"registration", QString::fromLatin1(m_registration.toHex())}};
    if (!m_updater->prepareRestart(data)) return installationFailed();
    m_phase = Restarting;
    m_deadline = QDeadlineTimer(10000);
    emit changed();
    s.send(Type::Restart, m_key);
}

bool PeerUpdate::restore(const QJsonObject &data, qint64 expires)
{
    const auto ms = expires - QDateTime::currentMSecsSinceEpoch();
    const auto key = lan::normalizeCode(data["key"].toString());
    const auto server = data["relay"].toString();
    const auto registration = QByteArray::fromHex(data["registration"].toString().toLatin1());
    const auto ip = QHostAddress(data["ip"].toString());
    const auto peer = QHostAddress(data["peer"].toString());
    const int port = data["port"].toInt();
    if (s.state() != Session::Idle || s.elevated() || s.m_locked || ms < 1 || ms > RestartTimeout
        || key.isEmpty() || !lan::initTls()) return false;
    if (!server.isEmpty()) {
        if (!relay::parse(server) || registration.size() != 32) return false;
    } else {
        const auto ep = std::find_if(s.m_endpoints.cbegin(), s.m_endpoints.cend(),
            [&](const auto &item) { return item.address == ip; });
        if (ep == s.m_endpoints.cend() || !(ep->accepts(peer) || (peer.isPrivateUse() && ip.isPrivateUse()))
            || port <= 0 || port > 65535 || (s.m_port && s.m_port != port)
            || !s.m_server.listen(ip, quint16(port))) return false;
        s.m_local = *ep;
    }
    m_restoring = true;
    m_resumed = true; // The reserved room/registration is for this restart only.
    m_expectedPeer = peer.toString();
    m_audio = data["audio"].toBool();
    m_deadline = QDeadlineTimer(ms);
    m_key = key;
    if (server.isEmpty()) s.transition(Session::Listening);
    else s.connectRelay(server, QString::fromLatin1(key), registration);
    emit changed();
    if (s.state() != Session::Idle) return true;
    reset();
    return false;
}

bool PeerUpdate::recover()
{
    if (s.m_locked || m_key.isEmpty() || (m_phase != Reconnecting &&
        !(m_phase == Restarting && s.state() == Session::Viewing))) return false;
    s.dropSocket();
    if (m_phase == Restarting) {
        m_phase = Reconnecting;
        if (s.accountSession()) s.account()->end();
        s.m_route = Session::Direct;
        s.m_relay = m_relay;
        s.transition(Session::Connecting);
        emit changed();
    } else if (s.state() == Session::Waiting) s.transition(Session::Connecting);
    m_retryAt = QDeadlineTimer(1000);
    return true;
}

void PeerUpdate::retry()
{
    if (!m_relay.isEmpty()) {
        s.connectRelay(m_relay, QString::fromLatin1(m_key), {});
        return;
    }
    auto *socket = new QSslSocket(&s);
    if (!lan::configure(socket, m_key, false, false, true, s.offerHevc(false))) {
        socket->deleteLater();
        return s.finish(tr("无法初始化更新重连。"));
    }
    s.attach(socket);
    socket->connectToHostEncrypted(m_address, m_port);
}

bool PeerUpdate::tick()
{
    if (!busy() && !m_restoring) return false;
    if (m_deadline.hasExpired()) {
        if (m_restoring || reconnecting() || (m_phase == Restarting && s.state() == Session::Viewing)) {
            s.finish(m_restoring ? tr("等待原主控端超时，请重新发起连接。") :
                tr("更新后重连超时，已停止等待。请检查被控端版本和登录状态，再重新连接。"));
            return true;
        }
        if (s.state() == Session::Sharing) installationFailed();
        else complete(tr("被控端更新响应超时。"));
        return false;
    }
    if (m_lastSecond != secondsLeft()) {
        m_lastSecond = secondsLeft();
        emit changed();
    }
    if (m_phase == Reconnecting) {
        if (!s.m_socket && m_retryAt.hasExpired()) retry();
        else if (s.m_socket && s.m_clock.elapsed() - s.m_handshakeAt > 5000) recover();
        return true;
    }
    return false;
}

void PeerUpdate::frameDecoded()
{
    if (m_phase != Verifying || m_version.isEmpty()) return;
    m_rolledBack = m_version != m_localVersion;
    complete(m_rolledBack ? tr("更新未完成，被控端仍为 v%1。已恢复控制。").arg(m_version) :
        tr("被控端已更新至 v%1，已恢复控制。").arg(m_version));
}
