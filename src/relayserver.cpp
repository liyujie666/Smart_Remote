#include "relayserver.h"
#include "relayprotocol.h"
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QTimer>
#include <utility>

class RelayPeer final : public QObject {
    enum Phase { Register, Waiting, Starting, Paired, Streaming, Closed };
    static constexpr qint64 Buffer = 256 * 1024;
    RelayServer &server;
    QTcpSocket *socket;
    QTimer timeout;
    Phase phase = Register;
    QByteArray challenge = relay::nonce(), room;
    RelayPeer *other = nullptr;
public:
    RelayPeer(RelayServer &owner, QTcpSocket *client) : QObject(&owner), server(owner), socket(client)
    {
        server.clients.insert(this);
        client->setParent(this);
        client->setReadBufferSize(Buffer);
        client->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        connect(client, &QTcpSocket::disconnected, this, [this] {
            if (phase == Streaming && other) {
                // Flush any outstanding TLS records, including an explicit Deny.
                auto *peer = std::exchange(other, nullptr);
                peer->other = nullptr;
                peer->timeout.start(1500);
                peer->socket->disconnectFromHost();
            }
            stop();
        });
        connect(client, &QTcpSocket::readyRead, this, &RelayPeer::read);
        connect(client, &QTcpSocket::bytesWritten, this, [this] {
            if (phase == Streaming && other) other->pump();
        });
        connect(&timeout, &QTimer::timeout, this, &RelayPeer::stop);
        timeout.start(10000);
        client->write(challenge);
        read();
    }

    void stop()
    {
        if (phase == Closed) return;
        if (phase == Waiting) server.waiting.remove(room);
        phase = Closed;
        server.clients.remove(this);
        socket->abort();
        if (auto *peer = std::exchange(other, nullptr)) {
            peer->other = nullptr;
            peer->stop();
        }
        deleteLater();
    }
    void keepAlive()
    {
        if (phase == Waiting && !socket->bytesToWrite()) socket->write("W", 1);
    }
    bool pendingFrom(const QHostAddress &address) const
    {
        return phase == Register && socket->peerAddress() == address;
    }
private:
    void read()
    {
        if (phase == Streaming) return pump();
        if (phase == Starting) {
            // Server-side TLS must be ready before the viewer sends ClientHello.
            if (socket->bytesAvailable() != 1 || socket->read(1) != "R") return stop();
            phase = other->phase = Streaming;
            timeout.start(60000);
            other->timeout.start(60000);
            other->socket->write("S", 1);
            return;
        }
        if (phase != Register) return stop();
        if (socket->bytesAvailable() < relay::RequestBytes) return;
        if (socket->bytesAvailable() != relay::RequestBytes) return stop();
        const auto data = socket->read(relay::RequestBytes);
        room = data.mid(5, relay::RoomBytes);
        const bool ticket = server.tickets.contains(room);
        if (relay::validRegistration(data, challenge, ticket ? server.tickets.value(room) : server.key)) {
            if (server.waiting.contains(room)) return stop();
            if (ticket) server.tickets.remove(room);
            server.waiting.insert(room, this);
            phase = Waiting;
            timeout.start(310000);
            socket->write("W", 1);
        } else if (data == relay::request(challenge, room, {})) {
            other = server.waiting.take(room);
            if (!other) return stop();
            other->other = this;
            phase = Paired;
            other->phase = Starting;
            other->timeout.start(10000);
            other->socket->write("S", 1);
        } else {
            stop();
        }
    }

    void pump()
    {
        if (phase != Streaming || !other || !socket->bytesAvailable()) return;
        auto *dest = other->socket;
        const auto space = Buffer - dest->bytesToWrite();
        if (space <= 0) return; // Retry from the destination's bytesWritten.
        const auto bytes = socket->read(space);
        if (bytes.isEmpty() || dest->write(bytes) != bytes.size()) return stop();
        timeout.start();
    }
};

RelayServer::RelayServer(QByteArray adminKey) : key(std::move(adminKey))
{
    setProxy(QNetworkProxy::NoProxy);
    auto *heartbeat = new QTimer(this);
    connect(heartbeat, &QTimer::timeout, this, [this] {
        for (auto *host : waiting.values()) host->keepAlive();
    });
    heartbeat->start(25000);
    connect(this, &QTcpServer::newConnection, this, [this] {
        while (auto *client = nextPendingConnection()) {
            int pending = 0;
            for (auto *peer : std::as_const(clients))
                if (peer->pendingFrom(client->peerAddress())) ++pending;
            if (pending < 8 && clients.size() < 128)
                new RelayPeer(*this, client);
            else {
                client->abort();
                client->deleteLater();
            }
        }
    });
}

void RelayServer::allow(QByteArray room, QByteArray registrationKey)
{
    if (room.size() == relay::RoomBytes && registrationKey.size() == 32)
        tickets.insert(room, registrationKey);
}

bool RelayServer::reserveUpdate(const QByteArray &room, const QByteArray &registrationKey)
{
    if (!isListening() || room.size() != 32 || registrationKey.size() != 32 ||
        tickets.size() >= 512 || tickets.contains(room) || waiting.contains(room)) return false;
    allow(room, registrationKey);
    QTimer::singleShot(120000, this, [this, room] { remove(room); });
    return true;
}

void RelayServer::remove(QByteArray room)
{
    tickets.remove(room);
    if (auto *peer = waiting.value(room)) peer->stop();
}

RelayServer::~RelayServer()
{
    close();
    while (!clients.isEmpty()) (*clients.cbegin())->stop();
}
