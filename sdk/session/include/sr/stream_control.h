#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace sr::session {
inline constexpr int LivenessMs = 10000;
inline constexpr int ConsentSeconds = 30;

struct VideoSettings {
    int height = 1080;
    int fps = 60;
    int bitrateKbps = 12000;
    bool hardware = true;
    bool jpegOnly = false;
    bool operator==(const VideoSettings &) const = default;

    static std::optional<VideoSettings> fromOptions(int height, int fps, int mbps, int mode);
};

// Time values in ms from a monotonic clock. The reliable stream keeps ACKs
// ordered, so each ACK retires the oldest frame on both endpoints.
class StreamControl {
public:
    static constexpr int MaxFrames = 12;
    void reset(VideoSettings settings, bool adaptive);
    VideoSettings target() const { return m_target; }
    VideoSettings current() const;
    bool adaptive() const { return m_adaptive; }
    int level() const { return m_level; }
    int delay() const { return m_delay; }
    int window() const;
    int audioQueueLimit() const;
    int pacingWait(std::int64_t now) const { return int(std::max<std::int64_t>(0, m_next - now)); }
    int pendingCount() const { return int(m_pending.size()); }
    bool ready(std::int64_t now, std::int64_t queued) const;
    bool stalled(std::int64_t now) const;
    bool push(std::int64_t now, int bytes, bool jpeg);
    bool ack(std::int64_t now);
    void sample(std::int64_t now, std::int64_t queued, std::int64_t elapsed = 1000);
private:
    int flightLimit() const;
    int queueLimit() const;
    bool full() const;
    struct Frame { std::int64_t sent; int bytes; };
    std::deque<Frame> m_pending;
    VideoSettings m_target;
    std::int64_t m_next = 0, m_pacedUntil = 0;
    int m_bytes = 0, m_drainLimit = 0, m_level = 0, m_delay = -1, m_base = -1;
    std::vector<int> m_times;
    std::int64_t m_ackedBytes = 0;
    int m_limited = 0, m_good = 0, m_bad = 0, m_settle = 0;
    int m_beforeCut = 0, m_probeInterval = 5, m_sinceProbe = -1;
    bool m_adaptive = true;
};
}
