#pragma once
#include <QTcpServer>
#include <QHash>
#include <QSet>

class RelayPeer;

// The relay only routes opaque TCP streams. It never connects to a destination
// specified by a peer, or terminates either endpoint's TLS connection.
class RelayServer final : public QTcpServer {
public:
    explicit RelayServer(QByteArray adminKey);
    ~RelayServer() override;
    void allow(QByteArray room, QByteArray registrationKey);
    bool reserveUpdate(const QByteArray &room, const QByteArray &registrationKey);
    void remove(QByteArray room);
private:
    friend class RelayPeer;
    QByteArray key;
    QHash<QByteArray, QByteArray> tickets;
    QHash<QByteArray, RelayPeer *> waiting;
    QSet<RelayPeer *> clients;
};
