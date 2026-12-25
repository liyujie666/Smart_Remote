#pragma once
#include "video.h"
#include <QQueue>

// Time values in ms from a monotonic clock. The reliable stream keeps ACKs
// ordered, so each ACK retires the oldest frame on both endpoints.
class StreamControl {
public:
    static constexpr int MaxFrames = 12;
    void reset(codec::VideoSettings settings, bool adaptive);
    codec::VideoSettings target() const { return m_target; }
    codec::VideoSettings current() const;
    bool adaptive() const { return m_adaptive; }
    int level() const { return m_level; }
    int delay() const { return m_delay; }
    int window() const;
    int audioQueueLimit() const;
    int pacingWait(qint64 now) const { return int(qMax<qint64>(0, m_next - now)); }
    int pendingCount() const { return int(m_pending.size()); }
    bool ready(qint64 now, qint64 queued) const;
    bool stalled(qint64 now) const;
    bool push(qint64 now, int bytes, bool jpeg);
    bool ack(qint64 now);
    void sample(qint64 now, qint64 queued, qint64 elapsed = 1000);
private:
    int flightLimit() const;
    int queueLimit() const;
    bool full() const;
    struct Frame { qint64 sent; int bytes; };
    QQueue<Frame> m_pending;
    codec::VideoSettings m_target;
    qint64 m_next = 0, m_pacedUntil = 0;
    int m_bytes = 0, m_drainLimit = 0, m_level = 0, m_delay = -1, m_base = -1;
    QList<int> m_times;
    qint64 m_ackedBytes = 0;
    int m_limited = 0, m_good = 0, m_bad = 0, m_settle = 0;
    int m_beforeCut = 0, m_probeInterval = 5, m_sinceProbe = -1;
    bool m_adaptive = true;
};
