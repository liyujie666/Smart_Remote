#pragma once

#include "punch.h"
#include <QPointer>
#include <QSet>
#include <bitset>

// One independent video epoch per fresh 32-byte key exchanged by the
// verified TLS peers. Delivery is authenticated and intentionally unordered.
class VideoDatagram final : public QObject {
    Q_OBJECT
public:
    static constexpr int MaxPlain = Punch::MaxDatagramPayload - 8 - 16;
    static QByteArray newKey();
    VideoDatagram() = default;
    ~VideoDatagram() override;
    bool start(Punch *transport, bool host, const QByteArray &key);
    void stop();
    bool send(const QByteArray &plain);

signals:
    void received(const QByteArray &plain);

private:
    void receive(const QByteArray &bytes);
    QPointer<Punch> m_transport;
    QMetaObject::Connection m_connection;
    QByteArray m_key;
    QSet<QByteArray> m_usedKeys;
    bool m_host = false;
    quint64 m_packet = 0, m_highest = 0;
    std::bitset<4096> m_seen;
};
