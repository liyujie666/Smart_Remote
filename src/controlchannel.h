#pragma once

#include "protocol.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QSet>
#include <QTimer>

class Punch;

// One direction of ordered input, with acknowledgements in the other.
// Both the direct path and the TLS safety path use the same event numbers.
// A new, random key sent by the host over the verified primary TLS connection
// starts each epoch. Never use the rendezvous server's UDP credential here.
class ControlChannel final : public QObject {
    Q_OBJECT
public:
    static QByteArray newKey();
    ControlChannel();
    bool start(Punch *transport, bool host, const QByteArray &key);
    void stop();
    bool active() const { return !m_key.isEmpty(); }
    bool send(wire::Type type, QByteArrayView payload = {});
    int pending() const { return outstanding() + int(!m_move.isEmpty()); }
    void receiveFallback(const QByteArray &bytes) { receive(bytes, true); }

signals:
    void received(const wire::Message &message);
    void fallback(const QByteArray &bytes);
    void expired();

private:
    struct Event { QByteArray record; qint64 sent; };
    void receive(const QByteArray &bytes, bool reliable);
    void track(const QByteArray &record);
    void transmit(bool reliable, int first, int count);
    int outstanding() const { return int(m_sent.size()); }
    void flushMove();
    void enqueue(const QByteArray &record, qint64 now);
    void tick();
    void schedule();
    void expire();

    QPointer<Punch> m_transport;
    QMetaObject::Connection m_connection;
    QTimer m_timer, m_moveTimer;
    QByteArray m_move;
    qint64 m_lastMove = -1000, m_moveAt = 0;
    QElapsedTimer m_clock;
    QByteArray m_key;
    bool m_host = false, m_resetting = false;
    quint64 m_packet = 0, m_latestPacket = 0, m_next = 1;
    QList<Event> m_sent;
    QSet<int> m_held;
    qint64 m_lastLive = 0, m_lastRepair = -1000, m_lastFallback = -1000;
};
