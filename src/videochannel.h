#pragma once

#include "protocol.h"
#include "videodatagram.h"
#include "videofec.h"
#include <QElapsedTimer>
#include <QTimer>
#include <map>

// TLS carries the ordered frame index and decoder ACKs. V/W datagrams carry
// the large payload and repair hints independently of the SRP1 byte stream.
class VideoChannel final : public QObject {
    Q_OBJECT
public:
    struct Stats {
        qint64 data = 0, parity = 0, parityBytes = 0, recovered = 0;
        qint64 retransmits = 0, requests = 0, backups = 0;
    };
    VideoChannel();
    bool start(Punch *transport, bool host, const QByteArray &key, bool fec = true);
    void stop();
    bool active() const { return m_active; }
    bool sendFrame(const QByteArray &frame, int kbps);
    void ack();
    void decoded(bool sendWatermark = true);
    bool stalled() const;
    int queuedBytes() const;
    bool receive(wire::Type type, const QByteArray &payload);
    int fence();
    const Stats &stats() const { return m_stats; }
signals:
    void reliable(wire::Type type, const QByteArray &payload);
    void frameReady(const QByteArray &frame);
    void acknowledged();
private:
    struct Out {
        QByteArray bytes, header;
        int next = 0, total = 0;
        bool backed = false;
        QList<qint64> repaired;
        QList<int> urgent;
    };
    struct In {
        vfec::Assembly assembly;
        quint32 format = 0, epoch = 0;
        QByteArray backup;
        qint64 first = -1, last = 0, asked = -1;
        bool requested = false, repeated = false;
        int highest = -1;
    };
    void datagram(const QByteArray &bytes);
    void tick();
    void drain();
    void confirm(quint64 through);
    void backup(quint64 id);
    void sendPiece(Out &out, int index, bool retry);
    void schedule();
    bool m_active = false, m_host = false, m_fec = false;
    VideoDatagram m_path;
    QElapsedTimer m_clock;
    QTimer m_timer;
    Stats m_stats;
    std::map<quint64, Out> m_out;
    std::map<quint64, In> m_in;
    // Up to one decode window can overtake its small TLS indexes. Each
    // entry must still match the later reliable header, in order.
    std::map<quint64, quint32> m_early;
    quint32 m_epoch = 0;
    quint64 m_index = 0, m_next = 1, m_acked = 0, m_tlsAcks = 0, m_decoded = 0;
    qint64 m_fallbackUntil = 0;
    qint64 m_lossUntil = 0, m_last = 0, m_credit = 0;
    int m_kbps = 0;
};
