#include "callroute.h"
#include "punch.h"
#include "relayprotocol.h"
#include <QJsonArray>
#include <QNetworkProxy>
#include <algorithm>
#include <utility>

CallRoute::CallRoute(QObject *parent, const QList<lan::Endpoint> &interfaces, quint16 port,
                     QHostAddress server, quint16 signalPort, QByteArray secret, bool host,
                     QHostAddress observed, bool hevc)
    : QTcpServer(parent), m_interfaces(interfaces), m_server(server), m_observed(observed),
      m_port(port), m_signalPort(signalPort), m_secret(std::move(secret)), m_host(host), m_hevc(hevc)
{
    setProxy(QNetworkProxy::NoProxy);
    m_deadline.setSingleShot(true);
    connect(&m_deadline, &QTimer::timeout, this, &CallRoute::fault);
}

void CallRoute::start()
{
    if (!m_host) return;
    QJsonArray addresses;
    // Match only configured private interfaces. The test harness only uses
    // loopback and must never expose its listener on a physical adapter.
    if (!m_interfaces.isEmpty() && listen(m_interfaces.first().address.isLoopback() ?
            QHostAddress::LocalHost : QHostAddress::AnyIPv4, m_port)) {
        for (const auto &ep : std::as_const(m_interfaces)) {
            const auto s = ep.address.toString();
            if (!addresses.contains(s)) addresses.append(s);
            if (addresses.size() == 16) break;
        }
    }
    emit signalPeer({{"op", "lan"}, {"addresses", addresses}, {"port", int(serverPort())}});
}

bool CallRoute::accepts(const QHostAddress &ip) const
{
    // Campus Wi-Fi and Ethernet may be routed across different subnets.
    // Only allow that exception for the private source observed by the hub.
    if (ip == m_observed && ip.isPrivateUse() && m_server.isPrivateUse()) return true;
    return std::any_of(m_interfaces.cbegin(), m_interfaces.cend(),
                       [&](const auto &ep) { return ep.accepts(ip); });
}

void CallRoute::incomingConnection(qintptr fd)
{
    auto *socket = new QSslSocket(this);
    if (!socket->setSocketDescriptor(fd) || m_socket || m_stage != "lan" || m_advancing ||
        !accepts(socket->peerAddress()) || !std::any_of(m_interfaces.cbegin(), m_interfaces.cend(),
            [&](const auto &ep) { return socket->localAddress() == ep.address; })) {
        socket->abort();
        socket->deleteLater();
        return;
    }
    attach(socket);
}

void CallRoute::message(const QJsonObject &msg)
{
    if (m_committed) return;
    const auto op = msg["op"].toString();
    const auto key = QByteArray::fromHex(msg["key"].toString().toLatin1());
    if (op == "lan" && !m_host && m_stage == "lan") {
        const int port = msg["port"].toInt();
        if (port <= 0 || port > 65535 || (m_port && port != m_port)) return advance();
        m_port = quint16(port);
        for (const auto address : msg["addresses"].toArray()) {
            const QHostAddress ip(address.toString());
            if (!accepts(ip) || m_candidates.contains(ip)) continue;
            if (ip == m_observed) m_candidates.prepend(ip);
            else m_candidates.append(ip);
        }
        tryNextAddress();
    } else if (op == "punch" && m_stage == "lan" && key.size() == 32) {
        switchTo("p2p");
        m_punch = new Punch(this);
        connect(m_punch, &Punch::ready, this, &CallRoute::attach);
        connect(m_punch, &Punch::failed, this, &CallRoute::fault);
        m_punch->start(m_server, m_signalPort, key, m_host);
        m_deadline.start(5700);
    } else if (op == "relay" && m_stage == "p2p") {
        switchTo("relay");
        m_relayPort = quint16(msg["port"].toInt());
        m_room = QByteArray::fromHex(msg["room"].toString().toLatin1());
        if (!m_relayPort || m_room.size() != 32 || (m_host && key.size() != 32)) return emit failed();
        m_ticket = key;
        m_deadline.start(12500);
        if (m_host) startRelay();
    } else if (op == "ready" && !m_host && m_stage == "relay" && !m_socket) {
        startRelay();
    } else if (op == "commit") {
        if (!m_up || !m_socket || !lan::verified(*m_socket)) return emit failed();
        m_committed = true;
        auto *socket = std::exchange(m_socket, nullptr);
        socket->disconnect(this);
        emit established(socket);
    }
}

void CallRoute::tryNextAddress()
{
    if (m_candidates.isEmpty()) return advance();
    auto *socket = new QSslSocket(this);
    m_deadline.start(1600);
    attach(socket);
    if (m_socket == socket) socket->connectToHostEncrypted(m_candidates.takeFirst().toString(), m_port);
}

void CallRoute::attach(QSslSocket *socket)
{
    socket->setParent(this);
    m_socket = socket;
    if (!lan::configure(socket, m_secret, m_host, m_punch != nullptr, true, m_hevc)) return emit failed();
    connect(socket, &QSslSocket::errorOccurred, this, &CallRoute::fault);
    connect(socket, &QSslSocket::disconnected, this, &CallRoute::fault);
    connect(socket, &QSslSocket::encrypted, this, [this] {
        if (!m_socket || !lan::verified(*m_socket)) return fault();
        m_up = true;
        close();
        m_deadline.stop();
        m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        emit signalPeer({{"op", "connected"}, {"stage", m_stage}});
    });
    if (m_stage == "relay" || (!m_host && m_stage == "lan")) return;
    if (m_host) socket->startServerEncryption();
    else socket->startClientEncryption();
}

void CallRoute::startRelay()
{
    auto *socket = new QSslSocket(this);
    attach(socket);
    if (m_socket != socket) return;
    connect(socket, &QSslSocket::readyRead, this, &CallRoute::relayData);
    socket->connectToHost(m_server, m_relayPort);
}

void CallRoute::relayData()
{
    auto *s = m_socket;
    if (!m_room.isEmpty()) {
        if (s->bytesAvailable() < relay::NonceBytes) return;
        const auto req = relay::request(s->read(relay::NonceBytes), m_room, m_ticket);
        m_room.clear();
        m_ticket.clear();
        if (s->write(req) != req.size()) return fault();
    }
    if (!s->bytesAvailable()) return;
    const auto status = s->read(1);
    if (status == "W" && m_host) return emit signalPeer({{"op", "ready"}});
    if (status != "S" || s->bytesAvailable()) return fault();
    disconnect(s, &QSslSocket::readyRead, this, &CallRoute::relayData);
    if (m_host) {
        if (s->write("R", 1) != 1) return fault();
        s->flush();
        if (s == m_socket) s->startServerEncryption();
    } else s->startClientEncryption();
}

void CallRoute::drop()
{
    m_deadline.stop();
    if (auto *socket = std::exchange(m_socket, nullptr)) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    if (auto *punch = std::exchange(m_punch, nullptr)) {
        punch->disconnect(this);
        punch->deleteLater();
    }
}

void CallRoute::cancel()
{
    close();
    drop();
    disconnect();
    deleteLater();
}

void CallRoute::switchTo(const QString &stage)
{
    close();
    drop();
    m_up = m_advancing = false;
    m_stage = stage;
    emit stageChanged();
}

void CallRoute::advance()
{
    if (m_advancing) return;
    m_advancing = true;
    close();
    drop();
    emit signalPeer({{"op", "next"}, {"stage", m_stage}});
}

void CallRoute::fault()
{
    if (m_committed || m_stage == "relay") return emit failed();
    if (m_stage == "lan" && !m_up) {
        drop();
        if (!m_host) tryNextAddress();
        return;
    }
    advance();
}
