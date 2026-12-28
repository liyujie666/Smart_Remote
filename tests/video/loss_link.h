#pragma once

#include <QElapsedTimer>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QHash>
#include <QTimer>
#include <QUdpSocket>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <queue>

// Loopback only. Each client first registers via its own outside port.
// Traffic to its peer arrives on the opposite mapping, as in punch_tests.
class LossLink final : public QObject {
public:
    struct Stats {
        // By sender. Count all offered datagrams, including drops. Both byte
        // counters include 20 bytes IPv4 + 8 bytes UDP per datagram.
        qint64 bytes = 0, datagrams = 0, data = 0, retries = 0;
        qint64 dropped = 0, outage = 0, overflow = 0; // outage is part of dropped
        qint64 sent = 0, sentBytes = 0, sendErrors = 0, maxLateUs = 0;
        // Arrival to ordered release per unique D packet, including zeros.
        QList<qint64> heldNs;
        qint64 reordered = 0, duplicates = 0, gaps = 0, gapMs = 0, maxGapMs = 0;
        qint64 control = 0, controlAcks = 0, controlBytes = 0, controlDrops = 0;
    };
    Stats stats[2]; // 0 host to viewer, 1 viewer to host

    bool setup(quint16 server)
    {
        m_server = server;
        for (int i : {0, 1}) {
            m_nat[i].setProxy(QNetworkProxy::NoProxy);
            if (!m_nat[i].bind(m_loop, 0, QAbstractSocket::DontShareAddress)) return false;
            m_nat[i].setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 2 * 1024 * 1024);
            connect(&m_nat[i], &QUdpSocket::readyRead, this, [this, i] { read(i); });
        }
        m_timer.setTimerType(Qt::PreciseTimer);
        connect(&m_timer, &QTimer::timeout, this, &LossLink::pump);
        return true;
    }

    quint16 port(int side) const { return m_nat[side].localPort(); }

    // Call once, after TLS warmup. The timer only dispatches due packets.
    // All admission, serialization, propagation and outage times are in ns.
    void begin(int kbps, int reverseKbps, int rttMs, int jitterMs,
               int lossPermille, int burst, int outageMs, quint32 seed, int reverseLossPermille = -1, bool manual = false)
    {
        m_burst = std::max(1, burst);
        for (int i : {0, 1}) {
            auto &d = m_dir[i];
            d.kbps = std::max(1, i ? reverseKbps : kbps);
            d.seed = mix((quint64(seed) << 1) | i);
            // Non-overlapping runs of B lost datagrams. To target marginal p,
            // trigger with probability p / (B - (B-1)*p) when outside a run.
            const int p = std::clamp(i && reverseLossPermille >= 0 ? reverseLossPermille : lossPermille, 0, 1000);
            d.threshold = (quint64(p) << 32) / (quint64(m_burst) * (1000 - p) + p);
        }
        m_delay = std::max(0, rttMs) * Ms / 2;
        m_jitter = std::max(0, jitterMs) * Ms;
        m_outageEnd = OutageStart + std::max(0, outageMs) * Ms;
        m_clock.start();
        if (!manual) m_timer.start(1);
    }

    void dispatchDue() { pump(); }

private:
    static constexpr qint64 Ms = 1000000, OutageStart = 2000 * Ms;
    struct Packet {
        qint64 due, order;
        QByteArray bytes;
        bool operator<(const Packet &b) const
        {
            return due != b.due ? due > b.due : order > b.order;
        }
    };
    struct Attempt { quint64 seq = 0, count = 0; };
    struct Direction {
        int kbps = 0, remaining = 0;
        quint64 seed = 0, next = 1, threshold = 0;
        qint64 freeAt = 0, highest = 0, gapStart = -1, gapTotal = 0;
        // The transport bounds the sequence span to 192. Keep separate
        // attempts for ACK and data, so retries don't shift first-send draws.
        std::array<Attempt, 512> data{}, ack{}, control{}, controlAck{};
        std::array<quint64, 256> other{};
        QHash<quint64, qint64> ahead;
        std::priority_queue<Packet> pending;
    } m_dir[2];
    const QHostAddress m_loop{QHostAddress::LocalHost};
    QUdpSocket m_nat[2];
    quint16 m_client[2]{}, m_server = 0;
    QElapsedTimer m_clock;
    QTimer m_timer;
    qint64 m_delay = 0, m_jitter = 0, m_outageEnd = 0;
    int m_burst = 1;

    // Stateless SplitMix64 mixing. No dependency on Qt's hash seed or
    // interleaving between directions. Only the clear SRP1 header is read.
    static quint64 mix(quint64 x)
    {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    static quint8 kind(const QByteArray &b)
    {
        return b.size() >= 30 && b.startsWith("SRP1") ? quint8(b[21]) : 0;
    }
    static quint64 sequence(const QByteArray &b) { return qFromBigEndian<quint64>(b.constData() + 22); }
    static bool controlPacket(const QByteArray &b) { return kind(b) == 'I' || kind(b) == 'J'; }

    quint64 draw(Direction &d, Stats &s, const QByteArray &b)
    {
        // The same impairment draw applies to legacy and cumulative ACKs.
        const auto k = kind(b) == 'C' ? quint8('A') : kind(b);
        const auto key = mix(d.seed ^ k);
        if (k != 'D' && k != 'A' && k != 'I' && k != 'J') return mix(key ^ d.other[k]++);
        const auto seq = sequence(b);
        auto &bank = k == 'D' ? d.data : k == 'A' ? d.ack : k == 'I' ? d.control : d.controlAck;
        auto &seen = bank[seq % bank.size()];
        if (seen.seq != seq) seen = {seq, 0};
        if (k == 'D') {
            ++s.data;
            s.retries += seen.count > 0;
        } else if (k == 'I' || k == 'J') {
            // Outer control IDs identify datagrams, not logical input events.
            s.control += k == 'I';
            s.controlAcks += k == 'J';
            s.controlBytes += b.size() + 28;
        }
        return mix(key ^ mix(seq) ^ (seen.count++ * 0x9e3779b97f4a7c15ULL));
    }

    qint64 propagation(const Direction &d, qint64 end, quint64 draw) const
    {
        if (!m_jitter) return m_delay;
        // Interpolate +/- jitter/2 every 100 ms (slower for large jitter).
        // Delay 1/64 by one extra jitter interval. Dispatch by arrival time,
        // allowing true overtaking without mutating or duplicating packets.
        const auto period = std::max(100 * Ms, 2 * m_jitter);
        const auto point = [&](quint64 n) { return double(mix(d.seed + n) >> 32) / 4294967296. - .5; };
        const auto n = end / period;
        const double t = double(end % period) / period;
        const auto change = qint64(m_jitter * ((1 - t) * point(n) + t * point(n + 1)));
        return std::max<qint64>(0, m_delay + change) + ((draw & 63) == 0 ? m_jitter : 0);
    }

    void enqueue(int side, const QByteArray &b)
    {
        auto &d = m_dir[side];
        auto &s = stats[side];
        const qint64 now = m_clock.nsecsElapsed(), bytes = b.size() + 28;
        ++s.datagrams;
        s.bytes += bytes;
        const auto random = draw(d, s, b);
        const auto end = std::max(now, d.freeAt) + (bytes * 8 * Ms + d.kbps - 1) / d.kbps;
        if (end - now > 250 * Ms) { ++s.overflow; return; }
        d.freeAt = end; // Random drops also consume the full wire budget.
        if (!d.remaining && (random >> 32) < d.threshold) d.remaining = m_burst;
        if (d.remaining) { --d.remaining; ++s.dropped; s.controlDrops += controlPacket(b); return; }
        d.pending.push({end + propagation(d, end, random), s.datagrams, b});
    }

    // Observe SRP1 receive order without buffering the actual stream. Only
    // closed gaps count: from first out-of-order D until the prefix catches up.
    static void received(Direction &d, Stats &s, quint64 seq, qint64 now)
    {
        if (seq < d.next || d.ahead.contains(seq)) { ++s.duplicates; return; }
        if (seq > d.next) {
            if (d.ahead.isEmpty()) d.gapStart = now;
            d.ahead.insert(seq, now);
            return;
        }
        s.heldNs.append(0);
        for (;;) {
            const auto it = d.ahead.find(++d.next);
            if (it == d.ahead.end()) break;
            s.heldNs.append(now - it.value());
            d.ahead.erase(it);
        }
        if (d.gapStart >= 0 && d.ahead.isEmpty()) {
            ++s.gaps;
            const auto gap = now - d.gapStart;
            d.gapTotal += gap;
            s.gapMs = d.gapTotal / Ms;
            s.maxGapMs = std::max(s.maxGapMs, gap / Ms);
            d.gapStart = -1;
        }
    }

    void pump()
    {
        for (int i : {0, 1}) {
            auto &d = m_dir[i];
            auto &s = stats[i];
            while (!d.pending.empty()) {
                const auto &p = d.pending.top();
                const auto now = m_clock.nsecsElapsed();
                if (now < p.due) break;
                s.maxLateUs = std::max(s.maxLateUs, (now - p.due) / 1000);
                // Black out both receivers at t=2 s, even for queued traffic
                // or a delayed timer that crosses a blackout boundary.
                if (now >= OutageStart && p.due < m_outageEnd && m_outageEnd > OutageStart) {
                    ++s.dropped;
                    ++s.outage;
                    s.controlDrops += controlPacket(p.bytes);
                } else if (m_nat[i].writeDatagram(p.bytes, m_loop, m_client[1 - i]) != p.bytes.size()) {
                    ++s.sendErrors;
                } else {
                    ++s.sent;
                    s.sentBytes += p.bytes.size() + 28;
                    s.reordered += p.order < d.highest;
                    d.highest = std::max(d.highest, p.order);
                    if (kind(p.bytes) == 'D') received(d, s, sequence(p.bytes), now);
                }
                d.pending.pop();
            }
        }
    }

    void read(int side)
    {
        auto &socket = m_nat[side];
        const int peer = 1 - side;
        for (int j = 0; j < 256 && socket.hasPendingDatagrams(); ++j) {
            const auto packet = socket.receiveDatagram();
            if (packet.senderAddress() != m_loop || packet.senderPort() <= 0) continue;
            const auto from = quint16(packet.senderPort());
            const auto b = packet.data();
            if (from == m_server) {
                if (m_client[side]) socket.writeDatagram(b, m_loop, m_client[side]);
            } else if (from == m_client[peer]) {
                if (m_clock.isValid()) enqueue(peer, b);
                else if (m_nat[peer].writeDatagram(b, m_loop, m_client[side]) == b.size() && kind(b) == 'D')
                    m_dir[peer].next = std::max(m_dir[peer].next, sequence(b) + 1);
            } else if (!m_client[side] || from == m_client[side]) {
                m_client[side] = from;
                socket.writeDatagram(b, m_loop, m_server);
            }
        }
        if (socket.hasPendingDatagrams()) QTimer::singleShot(0, this, [this, side] { read(side); });
    }
};
